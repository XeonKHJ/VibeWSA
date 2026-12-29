using System.Diagnostics;
using System.Text.Json.Nodes;
using Wsa.Host.Bridge;

namespace Wsa.Host.Control;

/// <summary>Target endpoint for host bridge connections: WHP named pipe (non-admin) or legacy Hyper-V socket.</summary>
internal readonly record struct BridgeTarget(Guid? VmId, string? PipePath)
{
    public bool IsPipe => !string.IsNullOrEmpty(PipePath);

    public BridgeClient ConnectOnce(TimeSpan timeout) =>
        IsPipe
            ? BridgeClient.ConnectPipe(PipePath!, timeout)
            : BridgeClient.Connect(VmId!.Value, timeout);

    public BridgeClient ConnectAndHelloWithRetry(TimeSpan total, out JsonObject hello, Action<string>? log = null)
    {
        if (IsPipe)
        {
            return BridgeClient.ConnectPipeAndHelloWithRetry(PipePath!, total, out hello, log: log);
        }
        var client = BridgeClient.ConnectWithRetry(VmId!.Value, total, log);
        hello = client.Hello();
        return client;
    }
}

/// <summary>
/// Executes the C1 acceptance sequence (docs/verification.md) over the host bridge only (zero ADB):
/// handshake, install, launch, rejection of invalid windows / unknown major / oversized frames,
/// reconnect, session replacement, and continued service afterwards.
/// </summary>
internal sealed class C1Acceptance
{
    private static readonly TimeSpan ReadTimeout = TimeSpan.FromSeconds(15);

    private readonly BridgeTarget target;
    private readonly TimeSpan initialWait;
    private readonly string apkPath;
    private readonly string packageName;
    private readonly List<(string Name, bool Passed, string Detail)> checks = [];
    private readonly Dictionary<string, string> summary = new(StringComparer.Ordinal);

    public C1Acceptance(BridgeTarget target, TimeSpan initialWait, string apkPath, string packageName)
    {
        this.target = target;
        this.initialWait = initialWait;
        this.apkPath = apkPath;
        this.packageName = packageName;
    }

    public int Run()
    {
        if (target.IsPipe)
        {
            summary["transport"] = "whp-named-pipe";
            summary["pipe_path"] = target.PipePath!;
        }
        else
        {
            summary["transport"] = "hyperv-hvsock";
            summary["vm_id"] = target.VmId!.Value.ToString();
            summary["service_id"] = HyperVSocketEndPoint.ServiceIdForVsockPort(BridgeProtocol.VsockPort).ToString();
        }
        try
        {
            RunSequence();
        }
        catch (Exception e)
        {
            Record("sequence", false, $"aborted: {e.GetType().Name}: {e.Message}");
        }

        var passed = checks.Count(c => c.Passed);
        summary["checks_passed"] = $"{passed}/{checks.Count}";
        summary["result"] = passed == checks.Count && checks.Count > 0 ? "PASS" : "FAIL";
        foreach (var (key, value) in summary)
        {
            Console.WriteLine($"{key}={value}");
        }

        return summary["result"] == "PASS" ? 0 : 1;
    }

    private void RunSequence()
    {
        var watch = Stopwatch.StartNew();
        var first = target.ConnectAndHelloWithRetry(initialWait, out var hello, m => Console.WriteLine($"note {m}"));
        Record("connect", true, $"{(target.IsPipe ? "whp-pipe" : "hvsock")} connected after {watch.Elapsed.TotalSeconds:F1}s");
        string sessionA;
        long taskId;
        using (first)
        {
            sessionA = (string?)hello["sessionId"] ?? "";
            Record("hello",
                (int?)hello["major"] == 1 &&
                sessionA.Length == 16 &&
                hello["selinuxEnforced"]?.GetValue<bool>() == true,
                hello.ToJsonString());
            summary["session_a"] = sessionA;
            summary["server"] = (string?)hello["server"] ?? "";
            summary["fingerprint"] = (string?)hello["fingerprint"] ?? "";
            summary["build_type"] = (string?)hello["buildType"] ?? "";
            summary["build_tags"] = (string?)hello["buildTags"] ?? "";
            summary["secure"] = hello["secure"]?.ToJsonString() ?? "";
            summary["debuggable"] = hello["debuggable"]?.ToJsonString() ?? "";
            summary["selinux_enforced"] = hello["selinuxEnforced"]?.ToJsonString() ?? "";
            summary["adb_tcp_port"] = hello["adbTcpPort"]?.ToJsonString() ?? "";

            Check("ping", () => { first.Ping(); return "ok"; });

            watch.Restart();
            var install = first.Install(apkPath, packageName);
            Record("install", (string?)install["packageName"] == packageName && install["versionCode"] is not null,
                $"{install.ToJsonString()} in {watch.Elapsed.TotalSeconds:F1}s");
            summary["version_code"] = install["versionCode"]?.ToJsonString() ?? "";

            var open = first.OpenApp(1, packageName);
            taskId = (long?)open["taskId"] ?? -1;
            Record("open-app", taskId > 0 && (int?)open["displayId"] == 0, open.ToJsonString());
            summary["task_id"] = taskId.ToString();
            summary["display_id"] = open["displayId"]?.ToJsonString() ?? "";
            summary["component"] = (string?)open["component"] ?? "";

            ExpectError("reject-unknown-window", "INVALID_WINDOW", false, () => first.CloseWindow(999));
            ExpectError("reject-window-zero", "INVALID_WINDOW", false, () => first.OpenApp(0, packageName));
            ExpectError("reject-window-in-use", "INVALID_WINDOW", false, () => first.OpenApp(1, packageName));
            ExpectError("reject-window-out-of-range", "INVALID_WINDOW", false, () => first.OpenApp(2147483648L, packageName));
            ExpectError("reject-unbound-focus", "INVALID_WINDOW", false,
                () => first.Request(BridgeProtocol.SetFocus, new JsonObject { ["windowId"] = 7 }, BridgeProtocol.RequestTimeout));
            ExpectError("reject-unknown-type", "UNKNOWN_TYPE", false,
                () => first.Request(0x0099, new JsonObject(), BridgeProtocol.RequestTimeout));
            ExpectError("reject-bad-sha256", "INSTALL_FAILED", false,
                () => first.Install(apkPath, packageName, new string('0', 64)));
            Check("serve-after-rejections", () => { first.Ping(); return "same connection still answers Ping"; });
        }

        Record("disconnect", true, "host closed session A");

        watch.Restart();
        using var second = target.ConnectAndHelloWithRetry(TimeSpan.FromSeconds(30), out var helloB);
        var sessionB = (string?)helloB["sessionId"] ?? "";
        Record("reconnect", sessionB.Length == 16 && sessionB != sessionA,
            $"new session {sessionB} after {watch.Elapsed.TotalSeconds:F1}s");
        summary["session_b"] = sessionB;
        ExpectError("reject-previous-session-window", "INVALID_WINDOW", false, () => second.CloseWindow(1));
        var reopen = second.OpenApp(1, packageName);
        Record("reopen-app", (long?)reopen["taskId"] > 0, $"{reopen.ToJsonString()} (session A task {taskId})");
        var close = second.CloseWindow(1);
        Record("close-window", (bool?)close["taskRemoved"] == true, close.ToJsonString());

        using (var third = target.ConnectOnce(TimeSpan.FromSeconds(5)))
        {
            var helloC = third.Hello();
            var replaced = ReadError(second);
            var closed = IsClosed(second);
            Record("session-replaced", replaced?.Code == "SESSION_REPLACED" && replaced.Fatal && closed,
                $"session {helloC["sessionId"]} took over; old connection got {replaced?.Code}, closed={closed}");
        }

        Violation("reject-unknown-major", "UNSUPPORTED_VERSION", c =>
        {
            try
            {
                c.Hello(major: 2);
            }
            catch (BridgeErrorException e)
            {
                summary["unsupported_version_reply"] = e.Error.ToJsonString();
                throw;
            }
        });
        Violation("reject-before-hello", "HELLO_REQUIRED", c => c.Ping());
        Violation("reject-oversized-json", "MESSAGE_TOO_LARGE", c =>
        {
            c.Hello();
            c.SendFrame(BridgeProtocol.OpenApp, c.NextRequestId(), [], declaredLength: BridgeProtocol.MaxJson + 1);
            ThrowIfError(c);
        });
        Violation("reject-oversized-data", "MESSAGE_TOO_LARGE", c =>
        {
            c.Hello();
            c.SendFrame(BridgeProtocol.InstallData, c.NextRequestId(), [], declaredLength: BridgeProtocol.MaxData + 1);
            ThrowIfError(c);
        });
        Violation("reject-bad-magic", "BAD_FRAME", c =>
        {
            c.Hello();
            c.SendFrame(BridgeProtocol.Ping, c.NextRequestId(), [], magic: 0xDEADBEEF);
            ThrowIfError(c);
        });
        Violation("hello-timeout", "TIMEOUT", ThrowIfError);

        using var last = target.ConnectAndHelloWithRetry(TimeSpan.FromSeconds(10), out _);
        last.Ping();
        var finalOpen = last.OpenApp(2, packageName);
        var finalClose = last.CloseWindow(2);
        Record("serve-after-violations", (long?)finalOpen["taskId"] > 0 && (bool?)finalClose["taskRemoved"] == true,
            $"{finalOpen.ToJsonString()} {finalClose.ToJsonString()}");
    }

    private void Violation(string name, string expectedCode, Action<BridgeClient> action)
    {
        using var client = target.ConnectOnce(TimeSpan.FromSeconds(5));
        try
        {
            action(client);
            Record(name, false, "no error was returned");
        }
        catch (BridgeErrorException e)
        {
            var closed = IsClosed(client);
            Record(name, e.Code == expectedCode && e.Fatal && closed,
                $"{e.Code} fatal={e.Fatal} closed={closed}: {e.Error["message"]}");
        }
        catch (Exception e)
        {
            Record(name, false, $"{e.GetType().Name}: {e.Message}");
        }
    }

    private void ExpectError(string name, string expectedCode, bool expectedFatal, Action action)
    {
        try
        {
            action();
            Record(name, false, "request unexpectedly succeeded");
        }
        catch (BridgeErrorException e)
        {
            Record(name, e.Code == expectedCode && e.Fatal == expectedFatal,
                $"{e.Code} fatal={e.Fatal}: {e.Error["message"]}");
        }
        catch (Exception e)
        {
            Record(name, false, $"{e.GetType().Name}: {e.Message}");
        }
    }

    private void Check(string name, Func<string> action)
    {
        try
        {
            Record(name, true, action());
        }
        catch (Exception e)
        {
            Record(name, false, $"{e.GetType().Name}: {e.Message}");
        }
    }

    private void Record(string name, bool passed, string detail)
    {
        checks.Add((name, passed, detail));
        Console.WriteLine($"check {name} {(passed ? "PASS" : "FAIL")} {detail}");
    }

    private static void ThrowIfError(BridgeClient client)
    {
        var error = ReadError(client);
        if (error is not null)
        {
            throw error;
        }
    }

    private static BridgeErrorException? ReadError(BridgeClient client)
    {
        var frame = client.ReadFrame(ReadTimeout);
        if (frame is null || frame.Type != BridgeProtocol.Error)
        {
            return null;
        }

        return new BridgeErrorException(frame.RequestId, JsonNode.Parse(frame.Payload)!.AsObject());
    }

    private static bool IsClosed(BridgeClient client)
    {
        try
        {
            return client.ReadFrame(TimeSpan.FromSeconds(5)) is null;
        }
        catch (BridgeClosedException)
        {
            return true;
        }
        catch (TimeoutException)
        {
            return false;
        }
    }
}
