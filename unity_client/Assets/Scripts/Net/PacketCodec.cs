// ==============================================================================
// PacketCodec.cs —— Unity 客户端二进制帧编解码器
//
// 与 C++ 服务端 src/protocol/PacketCodec.cpp 严格对齐：
//   [4 字节 body_len (Big-Endian)] [2 字节 msg_id (Big-Endian)] [body_len 字节 Protobuf]
// ==============================================================================

using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using Battle;
using Google.Protobuf;

namespace BattleClient.Net
{
    public struct RawPacket
    {
        public MsgID MsgId;
        public byte[] Body;
    }

    public static class PacketCodec
    {
        public const int HeaderSize = 6;
        public const int MaxBodyLen = 65536;

        /// 将 Protobuf 消息打包为带 6 字节大端包头的字节数组
        public static byte[] Encode(MsgID msgId, IMessage message)
        {
            byte[] body = message != null ? message.ToByteArray() : Array.Empty<byte>();
            byte[] packet = new byte[HeaderSize + body.Length];

            Span<byte> header = packet.AsSpan(0, HeaderSize);
            BinaryPrimitives.WriteUInt32BigEndian(header.Slice(0, 4), (uint)body.Length);
            BinaryPrimitives.WriteUInt16BigEndian(header.Slice(4, 2), (ushort)msgId);

            if (body.Length > 0)
            {
                Buffer.BlockCopy(body, 0, packet, HeaderSize, body.Length);
            }
            return packet;
        }
    }

    /// 流式拆包器：解决 TCP 粘包与半包问题（仅在后台接收线程中调用，无需加锁）
    public sealed class PacketDecoder
    {
        private readonly List<byte> _buffer = new List<byte>(8192);
        private int _readPos = 0;

        public void Feed(byte[] data, int count)
        {
            if (data == null || count <= 0) return;
            if (_readPos == _buffer.Count)
            {
                _buffer.Clear();
                _readPos = 0;
            }
            for (int i = 0; i < count; i++)
            {
                _buffer.Add(data[i]);
            }
        }

        public bool TryNext(out RawPacket packet, out bool protocolError)
        {
            packet = default;
            protocolError = false;

            int avail = _buffer.Count - _readPos;
            if (avail < PacketCodec.HeaderSize)
            {
                return false;
            }

            // 手动按 Big-Endian 读取 4 字节 body_len 与 2 字节 msg_id
            uint bodyLen = ((uint)_buffer[_readPos] << 24) |
                           ((uint)_buffer[_readPos + 1] << 16) |
                           ((uint)_buffer[_readPos + 2] << 8) |
                           _buffer[_readPos + 3];

            if (bodyLen > PacketCodec.MaxBodyLen)
            {
                protocolError = true;
                return false;
            }

            int totalLen = PacketCodec.HeaderSize + (int)bodyLen;
            if (avail < totalLen)
            {
                return false;
            }

            ushort msgIdVal = (ushort)((_buffer[_readPos + 4] << 8) | _buffer[_readPos + 5]);
            byte[] body = new byte[bodyLen];
            if (bodyLen > 0)
            {
                _buffer.CopyTo(_readPos + PacketCodec.HeaderSize, body, 0, (int)bodyLen);
            }

            packet = new RawPacket
            {
                MsgId = (MsgID)msgIdVal,
                Body = body
            };

            _readPos += totalLen;
            Compact();
            return true;
        }

        private void Compact()
        {
            if (_readPos >= _buffer.Count)
            {
                _buffer.Clear();
                _readPos = 0;
            }
            else if (_readPos > _buffer.Count / 2)
            {
                _buffer.RemoveRange(0, _readPos);
                _readPos = 0;
            }
        }
    }
}
