// ==============================================================================
// NetworkClient.cs —— Unity 异步 TCP 网络客户端
//
// 初学者要点：
//   1. TCP 读写放在后台 Task 中异步执行，防止网络阻塞导致 Unity 画面卡死。
//   2. 后台线程绝对不能直接操作 Unity 场景对象（Transform/GameObject），因此把拆好的包
//      放进 ConcurrentQueue，由主线程的 Update() 每帧取出分发给游戏逻辑。
//   3. 每 2 秒自动发送一次 C2SHeartbeat，防止 10 秒空闲被服务端踢掉，同时计算 RTT。
// ==============================================================================

using System;
using System.Collections.Concurrent;
using System.Net.Sockets;
using System.Threading;
using System.Threading.Tasks;
using Battle;
using Google.Protobuf;
using UnityEngine;

namespace BattleClient.Net
{
    public sealed class NetworkClient : MonoBehaviour
    {
        public bool IsConnected { get; private set; }
        public long LastRttMs { get; private set; }

        public event Action OnConnected;
        public event Action<string> OnDisconnected;
        public event Action<RawPacket> OnPacketReceived;

        private TcpClient _client;
        private NetworkStream _stream;
        private CancellationTokenSource _cts;

        private readonly ConcurrentQueue<RawPacket> _inbox = new ConcurrentQueue<RawPacket>();
        private readonly ConcurrentQueue<string> _statusEvents = new ConcurrentQueue<string>();
        private readonly ConcurrentQueue<byte[]> _outbox = new ConcurrentQueue<byte[]>();
        private readonly SemaphoreSlim _sendSignal = new SemaphoreSlim(0);

        private float _heartbeatTimer;
        private const float HeartbeatIntervalSec = 2.0f;

        public async void Connect(string host, int port)
        {
            Disconnect();

            _cts = new CancellationTokenSource();
            var token = _cts.Token;

            try
            {
                var client = new TcpClient { NoDelay = true };
                await client.ConnectAsync(host, port);
                if (token.IsCancellationRequested)
                {
                    client.Close();
                    return;
                }

                _client = client;
                _stream = client.GetStream();
                IsConnected = true;
                _heartbeatTimer = 0f;

                _statusEvents.Enqueue("CONNECTED");

                // 启动后台收包循环与串行发包循环
                _ = Task.Run(() => ReceiveLoopAsync(_stream, token), token);
                _ = Task.Run(() => SendLoopAsync(_stream, token), token);
            }
            catch (Exception ex)
            {
                _statusEvents.Enqueue("ERR:" + ex.Message);
            }
        }

        public void Disconnect()
        {
            if (_cts != null)
            {
                _cts.Cancel();
                _cts.Dispose();
                _cts = null;
            }
            if (_stream != null)
            {
                try { _stream.Close(); } catch { }
                _stream = null;
            }
            if (_client != null)
            {
                try { _client.Close(); } catch { }
                _client = null;
            }

            while (_outbox.TryDequeue(out _)) { }
            while (_inbox.TryDequeue(out _)) { }
            IsConnected = false;
        }

        public void Send(MsgID msgId, IMessage message)
        {
            if (!IsConnected) return;
            byte[] frame = PacketCodec.Encode(msgId, message);
            _outbox.Enqueue(frame);
            _sendSignal.Release();
        }

        private void Update()
        {
            // 1. 在主线程处理连接/断线事件
            while (_statusEvents.TryDequeue(out string ev))
            {
                if (ev == "CONNECTED")
                {
                    OnConnected?.Invoke();
                }
                else
                {
                    string reason = ev.StartsWith("ERR:") ? ev.Substring(4) : ev;
                    Disconnect();
                    OnDisconnected?.Invoke(reason);
                }
            }

            // 2. 在主线程派发所有收到的数据包
            while (_inbox.TryDequeue(out RawPacket pkt))
            {
                if (pkt.MsgId == MsgID.S2CHeartbeat)
                {
                    var hb = S2CHeartbeat.Parser.ParseFrom(pkt.Body);
                    long nowMs = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
                    if (nowMs >= (long)hb.ClientTimeMs)
                    {
                        LastRttMs = nowMs - (long)hb.ClientTimeMs;
                    }
                    continue;
                }
                OnPacketReceived?.Invoke(pkt);
            }

            // 3. 定时发送心跳
            if (IsConnected)
            {
                _heartbeatTimer += Time.unscaledDeltaTime;
                if (_heartbeatTimer >= HeartbeatIntervalSec)
                {
                    _heartbeatTimer = 0f;
                    var req = new C2SHeartbeat
                    {
                        ClientTimeMs = (ulong)DateTimeOffset.UtcNow.ToUnixTimeMilliseconds()
                    };
                    Send(MsgID.C2SHeartbeat, req);
                }
            }
        }

        private async Task ReceiveLoopAsync(NetworkStream stream, CancellationToken token)
        {
            byte[] buf = new byte[4096];
            var decoder = new PacketDecoder();

            try
            {
                while (!token.IsCancellationRequested)
                {
                    int n = await stream.ReadAsync(buf, 0, buf.Length, token);
                    if (n <= 0)
                    {
                        _statusEvents.Enqueue("Server closed connection");
                        break;
                    }

                    decoder.Feed(buf, n);
                    bool err;
                    while (decoder.TryNext(out RawPacket pkt, out err))
                    {
                        _inbox.Enqueue(pkt);
                    }
                    if (err)
                    {
                        _statusEvents.Enqueue("Protocol frame error");
                        break;
                    }
                }
            }
            catch (OperationCanceledException) { }
            catch (Exception ex)
            {
                if (!token.IsCancellationRequested)
                {
                    _statusEvents.Enqueue("Recv error: " + ex.Message);
                }
            }
        }

        private async Task SendLoopAsync(NetworkStream stream, CancellationToken token)
        {
            try
            {
                while (!token.IsCancellationRequested)
                {
                    await _sendSignal.WaitAsync(token);
                    while (_outbox.TryDequeue(out byte[] frame))
                    {
                        await stream.WriteAsync(frame, 0, frame.Length, token);
                    }
                }
            }
            catch (OperationCanceledException) { }
            catch (Exception ex)
            {
                if (!token.IsCancellationRequested)
                {
                    _statusEvents.Enqueue("Send error: " + ex.Message);
                }
            }
        }

        private void OnDestroy()
        {
            Disconnect();
        }
    }
}
