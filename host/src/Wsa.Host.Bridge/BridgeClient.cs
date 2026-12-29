using System.Buffers.Binary;
using System.Diagnostics;
using System.IO.Pipes;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;

namespace Wsa.Host.Bridge;

/// <summary>Host side of one bridge control connection (docs/protocol.md).</summary>
public sealed class BridgeClient : IDisposable
{
    private interface IBridgeTransport : IDisposable
    {
        void Send(ReadOnlySpan<byte> data);
        int Receive(byte[] buffer, int offset, int count, TimeSpan timeout);
    }

    private sealed class HyperVSocketTransport(Socket socket) : IBridgeTransport
    {
        public void Send(ReadOnlySpan<byte> data)
        {
            try
            {
                var offset = 0;
                while (offset < data.Length)
                {
                    var sent = socket.Send(data[offset..]);
                    if (sent == 0)
                    {
                        throw new BridgeClosedException("guest closed the connection while sending");
                    }
                    offset += sent;
                }
            }
            catch (SocketException e) when (e.SocketErrorCode is SocketError.ConnectionReset or SocketError.ConnectionAborted or SocketError.Shutdown)
            {
                throw new BridgeClosedException($"connection reset while sending: {e.SocketErrorCode}");
            }
        }

        public int Receive(byte[] buffer, int offset, int count, TimeSpan timeout)
        {
            socket.ReceiveTimeout = (int)Math.Clamp(timeout.TotalMilliseconds, 1, int.MaxValue);
            try
            {
                return socket.Receive(buffer, offset, count, SocketFlags.None);
            }
            catch (SocketException e) when (e.SocketErrorCode == SocketError.TimedOut)
            {
                throw new TimeoutException("timed out waiting for the guest", e);
            }
            catch (SocketException e) when (e.SocketErrorCode is SocketError.ConnectionReset or SocketError.ConnectionAborted)
            {
                throw new BridgeClosedException($"connection reset: {e.SocketErrorCode}");
            }
        }

        public void Dispose() => socket.Dispose();
    }

    private sealed class NamedPipeTransport(NamedPipeClientStream pipe) : IBridgeTransport
    {
        public void Send(ReadOnlySpan<byte> data)
        {
            try
            {
                pipe.Write(data);
                pipe.Flush();
            }
            catch (Exception e) when (e is IOException or ObjectDisposedException)
            {
                throw new BridgeClosedException($"named pipe closed while sending: {e.Message}");
            }
        }

        public int Receive(byte[] buffer, int offset, int count, TimeSpan timeout)
        {
            using var cts = new CancellationTokenSource(TimeSpan.FromMilliseconds(Math.Clamp(timeout.TotalMilliseconds, 1, int.MaxValue)));
            try
            {
                return pipe.ReadAsync(buffer.AsMemory(offset, count), cts.Token).AsTask().GetAwaiter().GetResult();
            }
            catch (OperationCanceledException e) when (cts.IsCancellationRequested)
            {
                throw new TimeoutException("timed out waiting for the guest", e);
            }
            catch (Exception e) when (e is IOException or ObjectDisposedException)
            {
                throw new BridgeClosedException($"named pipe closed: {e.Message}");
            }
        }

        public void Dispose() => pipe.Dispose();
    }

    private readonly IBridgeTransport transport;
    private uint nextRequestId = 1;

    private BridgeClient(IBridgeTransport transport)
    {
        this.transport = transport;
    }

    /// <summary>Session id returned by the last successful Hello.</summary>
    public string? SessionId { get; private set; }

    /// <summary>Returns the WHP crosvm non-admin named pipe path for a host GUID and guest vsock port.</summary>
    public static string PipePathForHostGuid(Guid hostGuid, uint port = BridgeProtocol.VsockPort) =>
        $@"\\.\pipe\{hostGuid:D}\vsock-guest-{port}";

    /// <summary>Connects once over Hyper-V socket; fails after <paramref name="connectTimeout"/> if nothing listens.</summary>
    public static BridgeClient Connect(Guid vmId, TimeSpan connectTimeout, uint port = BridgeProtocol.VsockPort)
    {
        var socket = new Socket(
            HyperVSocketEndPoint.HyperVAddressFamily,
            SocketType.Stream,
            HyperVSocketEndPoint.HyperVRawProtocol);
        try
        {
            socket.SetSocketOption(
                HyperVSocketEndPoint.HyperVRawOptionLevel,
                HyperVSocketEndPoint.ConnectTimeoutOption,
                (int)connectTimeout.TotalMilliseconds);
            socket.Connect(new HyperVSocketEndPoint(vmId, HyperVSocketEndPoint.ServiceIdForVsockPort(port)));
            return new BridgeClient(new HyperVSocketTransport(socket));
        }
        catch
        {
            socket.Dispose();
            throw;
        }
    }

    /// <summary>Connects once over a WHP non-admin named pipe bridged by crosvm to guest AF_VSOCK.</summary>
    public static BridgeClient ConnectPipe(string pipePath, TimeSpan connectTimeout)
    {
        var pipeName = NormalizePipeName(pipePath);
        var deadline = Stopwatch.StartNew();
        while (true)
        {
            var remaining = connectTimeout - deadline.Elapsed;
            if (remaining <= TimeSpan.Zero)
            {
                throw new TimeoutException($"timed out connecting to named pipe {pipePath}");
            }
            var pipe = new NamedPipeClientStream(".", pipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
            try
            {
                pipe.Connect((int)Math.Clamp(remaining.TotalMilliseconds, 1, int.MaxValue));
                return new BridgeClient(new NamedPipeTransport(pipe));
            }
            catch (Exception e) when (e is IOException or TimeoutException && deadline.Elapsed < connectTimeout)
            {
                pipe.Dispose();
                Thread.Sleep(50);
            }
            catch
            {
                pipe.Dispose();
                throw;
            }
        }
    }

    /// <summary>Retries <see cref="Connect"/> until the guest listens or <paramref name="total"/> elapses.</summary>
    public static BridgeClient ConnectWithRetry(Guid vmId, TimeSpan total, Action<string>? log = null)
    {
        var watch = Stopwatch.StartNew();
        var attempts = 0;
        while (true)
        {
            attempts++;
            try
            {
                var client = Connect(vmId, TimeSpan.FromSeconds(3));
                log?.Invoke($"connected after {attempts} attempt(s), {watch.Elapsed.TotalSeconds:F1}s");
                return client;
            }
            catch (SocketException e) when (watch.Elapsed < total &&
                e.SocketErrorCode is SocketError.TimedOut or SocketError.ConnectionRefused
                    or SocketError.ConnectionReset or SocketError.HostUnreachable or SocketError.NetworkUnreachable)
            {
                Thread.Sleep(1000);
            }
        }
    }

    /// <summary>
    /// Retries connecting over WHP named pipe AND completing the initial Hello handshake until
    /// WsaBridge is listening on guest AF_VSOCK or <paramref name="total"/> elapses.
    /// </summary>
    public static BridgeClient ConnectPipeAndHelloWithRetry(
        string pipePath,
        TimeSpan total,
        out JsonObject hello,
        int major = BridgeProtocol.Major,
        int minor = BridgeProtocol.Minor,
        string clientName = "wsa-hostctl",
        Action<string>? log = null)
    {
        var watch = Stopwatch.StartNew();
        var attempts = 0;
        while (true)
        {
            attempts++;
            BridgeClient? client = null;
            try
            {
                var remaining = total - watch.Elapsed;
                var stepTimeout = remaining < TimeSpan.FromSeconds(5) ? remaining : TimeSpan.FromSeconds(5);
                if (stepTimeout <= TimeSpan.Zero)
                {
                    stepTimeout = TimeSpan.FromSeconds(1);
                }
                client = ConnectPipe(pipePath, stepTimeout);
                hello = client.Hello(major, minor, clientName);
                log?.Invoke($"named-pipe connected and handshaked after {attempts} attempt(s), {watch.Elapsed.TotalSeconds:F1}s");
                return client;
            }
            catch (Exception e) when (watch.Elapsed < total &&
                e is TimeoutException or IOException or BridgeClosedException)
            {
                client?.Dispose();
                Thread.Sleep(500);
            }
            catch
            {
                client?.Dispose();
                throw;
            }
        }
    }

    public JsonObject Hello(int major = BridgeProtocol.Major, int minor = BridgeProtocol.Minor, string client = "wsa-hostctl")
    {
        var response = Request(
            BridgeProtocol.Hello,
            new JsonObject { ["major"] = major, ["minor"] = minor, ["client"] = client },
            BridgeProtocol.RequestTimeout);
        SessionId = (string?)response["sessionId"];
        return response;
    }

    public void Ping() => Request(BridgeProtocol.Ping, null, BridgeProtocol.RequestTimeout);

    /// <summary>Streams an APK and waits for PackageInstaller's result.</summary>
    public JsonObject Install(string apkPath, string packageName, string? sha256Override = null)
    {
        var bytes = File.ReadAllBytes(apkPath);
        var sha256 = sha256Override ?? Convert.ToHexStringLower(SHA256.HashData(bytes));
        var requestId = NextRequestId();
        Exchange(
            BridgeProtocol.InstallBegin,
            requestId,
            Json(new JsonObject { ["packageName"] = packageName, ["size"] = bytes.LongLength, ["sha256"] = sha256 }),
            BridgeProtocol.RequestTimeout);
        for (var offset = 0; offset < bytes.Length; offset += BridgeProtocol.MaxData)
        {
            var count = Math.Min(BridgeProtocol.MaxData, bytes.Length - offset);
            SendFrame(BridgeProtocol.InstallData, requestId, bytes.AsSpan(offset, count));
        }

        return Exchange(BridgeProtocol.InstallCommit, requestId, Json(new JsonObject()), BridgeProtocol.InstallCommitTimeout);
    }

    public JsonObject OpenApp(
        long windowId,
        string packageName,
        string? activity = null,
        int? width = null,
        int? height = null,
        int? densityDpi = null,
        int? fps = null,
        bool lowLatency = false,
        IReadOnlyDictionary<string, string>? stringExtras = null)
    {
        var payload = new JsonObject { ["windowId"] = windowId, ["packageName"] = packageName };
        if (activity is not null)
        {
            payload["activity"] = activity;
        }
        if (width.HasValue != height.HasValue || width.HasValue != densityDpi.HasValue)
        {
            throw new ArgumentException("width, height and densityDpi must be supplied together");
        }
        if (width.HasValue)
        {
            payload["width"] = width.Value;
            payload["height"] = height!.Value;
            payload["densityDpi"] = densityDpi!.Value;
            if (fps.HasValue)
            {
                payload["fps"] = fps.Value;
            }
            if (lowLatency)
            {
                payload["lowLatency"] = true;
            }
        }
        else if (fps.HasValue)
        {
            throw new ArgumentException("fps requires width, height and densityDpi");
        }
        if (stringExtras is { Count: > 0 })
        {
            if (stringExtras.Count > 8)
            {
                throw new ArgumentException("at most 8 string extras are supported");
            }
            var extras = new JsonObject();
            foreach (var (key, value) in stringExtras)
            {
                if (key.Length is < 1 or > 64 || !key.All(c =>
                        c is (>= 'A' and <= 'Z') or (>= 'a' and <= 'z')
                            or (>= '0' and <= '9') or '.' or '_' or '-'))
                {
                    throw new ArgumentException($"invalid launch extra name: {key}");
                }
                if (value.Length > 4096)
                {
                    throw new ArgumentException($"launch extra is too long: {key}");
                }
                extras[key] = value;
            }
            payload["stringExtras"] = extras;
        }

        return Request(BridgeProtocol.OpenApp, payload, BridgeProtocol.RequestTimeout);
    }

    public JsonObject CloseWindow(long windowId) =>
        Request(BridgeProtocol.CloseWindow, new JsonObject { ["windowId"] = windowId }, BridgeProtocol.RequestTimeout);

    public JsonObject UpdateGeometry(
        long windowId,
        int width,
        int height,
        int densityDpi,
        int expectedGeometryVersion) =>
        Request(
            BridgeProtocol.UpdateGeometry,
            new JsonObject
            {
                ["windowId"] = windowId,
                ["width"] = width,
                ["height"] = height,
                ["densityDpi"] = densityDpi,
                ["expectedGeometryVersion"] = expectedGeometryVersion,
            },
            BridgeProtocol.RequestTimeout);

    public JsonObject UpdateGeometry(
        long windowId,
        int width,
        int height,
        int densityDpi,
        int expectedGeometryVersion,
        bool lowLatency) =>
        Request(
            BridgeProtocol.UpdateGeometry,
            new JsonObject
            {
                ["windowId"] = windowId,
                ["width"] = width,
                ["height"] = height,
                ["densityDpi"] = densityDpi,
                ["expectedGeometryVersion"] = expectedGeometryVersion,
                ["lowLatency"] = lowLatency,
            },
            BridgeProtocol.RequestTimeout);

    public JsonObject SetFocus(long windowId, bool focused) =>
        Request(
            BridgeProtocol.SetFocus,
            new JsonObject { ["windowId"] = windowId, ["focused"] = focused },
            BridgeProtocol.RequestTimeout);

    public JsonObject Input(long windowId, JsonObject input)
    {
        var payload = (JsonObject)input.DeepClone();
        payload["windowId"] = windowId;
        return Request(BridgeProtocol.Input, payload, BridgeProtocol.RequestTimeout);
    }

    /// <summary>Sends a JSON request and returns the matching response payload.</summary>
    public JsonObject Request(ushort type, JsonObject? payload, TimeSpan timeout) =>
        Exchange(type, NextRequestId(), payload is null ? [] : Json(payload), timeout);

    /// <summary>Writes one frame. <paramref name="declaredLength"/> lets tests lie about the payload size.</summary>
    public void SendFrame(ushort type, uint requestId, ReadOnlySpan<byte> payload, uint? declaredLength = null, uint magic = BridgeProtocol.Magic)
    {
        Span<byte> header = stackalloc byte[BridgeProtocol.HeaderSize];
        BinaryPrimitives.WriteUInt32LittleEndian(header, magic);
        BinaryPrimitives.WriteUInt16LittleEndian(header[4..], type);
        BinaryPrimitives.WriteUInt16LittleEndian(header[6..], 0);
        BinaryPrimitives.WriteUInt32LittleEndian(header[8..], requestId);
        BinaryPrimitives.WriteUInt32LittleEndian(header[12..], declaredLength ?? (uint)payload.Length);
        transport.Send(header);
        if (!payload.IsEmpty)
        {
            transport.Send(payload);
        }
    }

    /// <summary>Reads one frame; returns null when the guest closed the connection between frames.</summary>
    public BridgeFrame? ReadFrame(TimeSpan timeout)
    {
        var watch = Stopwatch.StartNew();
        var header = new byte[BridgeProtocol.HeaderSize];
        if (!ReceiveExactly(header, allowEof: true, timeout, watch))
        {
            return null;
        }

        if (BinaryPrimitives.ReadUInt32LittleEndian(header) != BridgeProtocol.Magic)
        {
            throw new InvalidDataException("guest sent a frame with a bad magic value");
        }

        var type = BinaryPrimitives.ReadUInt16LittleEndian(header.AsSpan(4));
        var requestId = BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(8));
        var length = BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(12));
        if (length > BridgeProtocol.MaxData)
        {
            throw new InvalidDataException($"guest frame length {length} exceeds the limit");
        }

        var payload = new byte[length];
        if (length > 0)
        {
            ReceiveExactly(payload, allowEof: false, timeout, watch);
        }
        return new BridgeFrame(type, requestId, payload);
    }

    public uint NextRequestId() => nextRequestId++;

    public void Dispose() => transport.Dispose();

    private JsonObject Exchange(ushort type, uint requestId, byte[] payload, TimeSpan timeout)
    {
        SendFrame(type, requestId, payload);
        var deadline = Stopwatch.StartNew();
        while (true)
        {
            var remaining = timeout - deadline.Elapsed;
            if (remaining <= TimeSpan.Zero)
            {
                throw new TimeoutException($"no response to request {requestId} within {timeout.TotalSeconds}s");
            }

            var frame = ReadFrame(remaining) ?? throw new BridgeClosedException("guest closed the connection");
            if (frame.Type == BridgeProtocol.Error)
            {
                var error = ParseJson(frame.Payload);
                if (frame.RequestId == requestId || (bool?)error["fatal"] == true)
                {
                    throw new BridgeErrorException(frame.RequestId, error);
                }

                continue;
            }

            if (frame.RequestId != requestId)
            {
                continue;
            }

            if (frame.Type != (BridgeProtocol.Response | type))
            {
                throw new InvalidDataException($"unexpected response type 0x{frame.Type:x4} for request type 0x{type:x4}");
            }

            return ParseJson(frame.Payload);
        }
    }

    private bool ReceiveExactly(byte[] buffer, bool allowEof, TimeSpan timeout, Stopwatch watch)
    {
        var offset = 0;
        while (offset < buffer.Length)
        {
            var remaining = timeout - watch.Elapsed;
            if (remaining <= TimeSpan.Zero)
            {
                throw new TimeoutException("timed out waiting for the guest");
            }

            var count = transport.Receive(buffer, offset, buffer.Length - offset, remaining);
            if (count == 0)
            {
                if (offset == 0 && allowEof)
                {
                    return false;
                }

                throw new BridgeClosedException("guest closed the connection inside a frame");
            }

            offset += count;
        }

        return true;
    }

    private static string NormalizePipeName(string pipePath)
    {
        const string Prefix = @"\\.\pipe\";
        if (pipePath.StartsWith(Prefix, StringComparison.OrdinalIgnoreCase))
        {
            return pipePath[Prefix.Length..];
        }
        return pipePath;
    }

    private static byte[] Json(JsonObject value) => Encoding.UTF8.GetBytes(value.ToJsonString());

    private static JsonObject ParseJson(byte[] payload) =>
        payload.Length == 0 ? [] : JsonNode.Parse(payload)?.AsObject() ?? [];
}
