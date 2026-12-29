using System.Text.Json.Nodes;
using Wsa.Host.Bridge;
using Wsa.Host.Control;

const string Usage = """
    usage: wsa-hostctl <command> (--pipe <path> | --host-guid <guid> | --vm-id <guid>) [options]

    commands (each opens its own session; window mappings end with the connection):
      hello                                     handshake and print the session
      ping                                      handshake, then Ping
      install --apk <path> --package <name>     stream an APK to PackageInstaller
      open --window <id> --package <name> [--activity <name>] [--network-url <url>]
      c1-acceptance --apk <path> --package <name> [--wait-seconds <n>]
                                                run the C1 acceptance sequence

    transport (pick one):
      --pipe <path>        WHP non-admin named pipe (e.g. \\.\pipe\<guid>\vsock-guest-22355)
      --host-guid <guid>   WHP crosvm --host-guid (maps to \\.\pipe\<guid>\vsock-guest-22355)
      --vm-id <guid>       legacy Hyper-V VM GUID (AF_HYPERV, requires admin)

    options:
      --wait-seconds <n>   keep retrying the connection for n seconds (default 5)
    """;

try
{
    if (args.Length == 0 || args[0] is "-h" or "--help")
    {
        Console.WriteLine(Usage);
        return 2;
    }

    var command = args[0];
    var options = ParseOptions(args.AsSpan(1));
    var target = ParseTarget(options);
    var wait = TimeSpan.FromSeconds(int.Parse(options.GetValueOrDefault("wait-seconds", "5")));

    if (command == "c1-acceptance")
    {
        return new C1Acceptance(target, wait, Required(options, "apk"), Required(options, "package")).Run();
    }

    using var client = target.ConnectAndHelloWithRetry(wait, out var hello, Console.WriteLine);
    Print("hello", hello);
    switch (command)
    {
        case "hello":
            break;
        case "ping":
            client.Ping();
            Console.WriteLine("ping ok");
            break;
        case "install":
            Print("install", client.Install(Required(options, "apk"), Required(options, "package")));
            break;
        case "open":
            IReadOnlyDictionary<string, string>? stringExtras =
                options.TryGetValue("network-url", out var networkUrl)
                    ? new Dictionary<string, string> { ["network_url"] = networkUrl }
                    : null;
            Print("open", client.OpenApp(
                long.Parse(Required(options, "window")),
                Required(options, "package"),
                options.GetValueOrDefault("activity"),
                stringExtras: stringExtras));
            break;
        default:
            Console.Error.WriteLine($"unknown command: {command}");
            Console.Error.WriteLine(Usage);
            return 2;
    }

    return 0;
}
catch (BridgeErrorException e)
{
    Console.Error.WriteLine($"guest error {e.Code} (fatal={e.Fatal}): {e.Error["message"]}");
    return 1;
}
catch (Exception e) when (e is ArgumentException or FormatException or KeyNotFoundException)
{
    Console.Error.WriteLine(e.Message);
    Console.Error.WriteLine(Usage);
    return 2;
}

static BridgeTarget ParseTarget(Dictionary<string, string> options)
{
    if (options.TryGetValue("pipe", out var pipePath))
    {
        return new BridgeTarget(null, pipePath);
    }
    if (options.TryGetValue("host-guid", out var hostGuid))
    {
        return new BridgeTarget(null, BridgeClient.PipePathForHostGuid(Guid.Parse(hostGuid)));
    }
    if (options.TryGetValue("vm-id", out var vmId))
    {
        return new BridgeTarget(Guid.Parse(vmId), null);
    }
    throw new ArgumentException("one of --pipe, --host-guid, or --vm-id is required");
}

static void Print(string label, JsonObject value) => Console.WriteLine($"{label} {value.ToJsonString()}");

static string Required(Dictionary<string, string> options, string name) =>
    options.TryGetValue(name, out var value) ? value : throw new ArgumentException($"--{name} is required");

static Dictionary<string, string> ParseOptions(ReadOnlySpan<string> args)
{
    var options = new Dictionary<string, string>(StringComparer.Ordinal);
    for (var i = 0; i < args.Length; i++)
    {
        if (!args[i].StartsWith("--", StringComparison.Ordinal) || i + 1 >= args.Length)
        {
            throw new ArgumentException($"unexpected argument: {args[i]}");
        }

        options[args[i][2..]] = args[++i];
    }

    return options;
}
