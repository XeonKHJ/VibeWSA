namespace Wsa.Host.Bridge;

/// <summary>Wire constants of the host bridge protocol, version 1 (docs/protocol.md).</summary>
public static class BridgeProtocol
{
    public const uint VsockPort = 0x5753;
    public const uint VideoVsockPort = 0x5754;
    public const uint Magic = 0x42415357;
    public const int HeaderSize = 16;
    public const int Major = 1;
    public const int Minor = 12;
    public const int MaxJson = 64 * 1024;
    public const int MaxData = 1024 * 1024;
    public const int SharedGetHeaderSize = 20;
    public const int FastInputSize = 32;
    public const int FastGamepadSize = 44;
    public const int FastInputMaxSize = 296;

    public const ushort Hello = 0x0001;
    public const ushort Ping = 0x0002;
    public const ushort InstallBegin = 0x0010;
    public const ushort InstallData = 0x0011;
    public const ushort InstallCommit = 0x0012;
    public const ushort ListApps = 0x0013;
    public const ushort UninstallApp = 0x0014;
    public const ushort GetAppIcon = 0x0015;
    public const ushort OpenApp = 0x0020;
    public const ushort CloseWindow = 0x0021;
    public const ushort UpdateGeometry = 0x0022;
    public const ushort SetFocus = 0x0023;
    public const ushort Input = 0x0024;
    public const ushort FastInput = 0x0025;
    public const ushort SetNetworkConfig = 0x0026;
    public const ushort StreamHello = 0x0030;
    public const ushort VideoFrame = 0x0031;
    public const ushort GetClipboard = 0x0040;
    public const ushort SetClipboard = 0x0041;
    public const ushort SharedList = 0x0042;
    public const ushort SharedPutBegin = 0x0043;
    public const ushort SharedPutData = 0x0044;
    public const ushort SharedPutCommit = 0x0045;
    public const ushort SharedGet = 0x0046;
    public const ushort SharedDelete = 0x0047;
    public const ushort GetNotifications = 0x0050;
    public const ushort NotificationAction = 0x0051;
    public const ushort GetGmsStatus = 0x0052;
    public const ushort SetGmsControl = 0x0053;
    public const ushort Response = 0x8000;
    public const ushort Error = 0xFFFF;

    public static readonly TimeSpan RequestTimeout = TimeSpan.FromSeconds(30);
    public static readonly TimeSpan InstallCommitTimeout = TimeSpan.FromSeconds(180);
}
