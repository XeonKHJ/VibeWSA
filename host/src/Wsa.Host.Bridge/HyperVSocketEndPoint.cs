using System.Net;
using System.Net.Sockets;

namespace Wsa.Host.Bridge;

/// <summary>SOCKADDR_HV endpoint for <c>AF_HYPERV</c> sockets.</summary>
public sealed class HyperVSocketEndPoint : EndPoint
{
    public const AddressFamily HyperVAddressFamily = (AddressFamily)34;
    public const ProtocolType HyperVRawProtocol = (ProtocolType)1;
    public const SocketOptionLevel HyperVRawOptionLevel = (SocketOptionLevel)1;
    public const SocketOptionName ConnectTimeoutOption = (SocketOptionName)1;

    // USHORT Family; USHORT Reserved; GUID VmId; GUID ServiceId;
    private const int SockaddrSize = 36;

    public HyperVSocketEndPoint(Guid vmId, Guid serviceId)
    {
        VmId = vmId;
        ServiceId = serviceId;
    }

    public Guid VmId { get; }

    public Guid ServiceId { get; }

    public override AddressFamily AddressFamily => HyperVAddressFamily;

    /// <summary>Maps a Linux vsock port to the service GUID used by the guest's hv_sock driver.</summary>
    public static Guid ServiceIdForVsockPort(uint port) =>
        new($"{port:x8}-facb-11e6-bd58-64006a7986d3");

    public override SocketAddress Serialize()
    {
        var address = new SocketAddress(HyperVAddressFamily, SockaddrSize);
        Span<byte> guid = stackalloc byte[16];
        VmId.TryWriteBytes(guid);
        for (var i = 0; i < 16; i++)
        {
            address[4 + i] = guid[i];
        }

        ServiceId.TryWriteBytes(guid);
        for (var i = 0; i < 16; i++)
        {
            address[20 + i] = guid[i];
        }

        return address;
    }

    public override EndPoint Create(SocketAddress socketAddress)
    {
        var vm = new byte[16];
        var service = new byte[16];
        for (var i = 0; i < 16; i++)
        {
            vm[i] = socketAddress[4 + i];
            service[i] = socketAddress[20 + i];
        }

        return new HyperVSocketEndPoint(new Guid(vm), new Guid(service));
    }

    public override string ToString() => $"hvsock://{VmId}/{ServiceId}";
}
