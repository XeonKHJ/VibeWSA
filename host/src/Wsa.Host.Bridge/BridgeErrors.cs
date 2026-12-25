using System.Text.Json.Nodes;

namespace Wsa.Host.Bridge;

/// <summary>An Error frame returned by the guest.</summary>
public sealed class BridgeErrorException : Exception
{
    public BridgeErrorException(uint requestId, JsonObject error)
        : base($"{error["code"]}: {error["message"]}")
    {
        RequestId = requestId;
        Error = error;
        Code = (string?)error["code"] ?? "?";
        Fatal = (bool?)error["fatal"] ?? false;
    }

    public uint RequestId { get; }

    public string Code { get; }

    public bool Fatal { get; }

    public JsonObject Error { get; }
}

/// <summary>The guest closed the connection.</summary>
public sealed class BridgeClosedException : Exception
{
    public BridgeClosedException(string message)
        : base(message)
    {
    }
}

/// <summary>One decoded frame.</summary>
public sealed record BridgeFrame(ushort Type, uint RequestId, byte[] Payload);
