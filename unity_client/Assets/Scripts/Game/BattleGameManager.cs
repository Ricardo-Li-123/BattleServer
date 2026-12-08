// ==============================================================================
// BattleGameManager.cs —— 战斗客户端主控制器（UI + 预测回滚 + 快照插值）
//
// 核心同步机制说明（对应规划文档第 1.2 节与 Phase 6）：
//   1. 20Hz 固定输入：FixedUpdate() 每 0.05s 采集 WASD + 鼠标瞄准 + 左键开火，
//      分配自增 seq 发往服务端，同时记录到本地 pendingInputs 队列做前端预测。
//   2. 本地预测回滚（Prediction & Reconciliation）：
//      收到 S2CWorldSnapshot 时，以权威坐标为起点，丢弃 seq <= last_processed_seq
//      的已确认输入，重放尚未被服务端处理的输入，再平滑修正本地角色位置。
//   3. 远端快照插值（Entity Interpolation）：
//      对远端玩家和子弹，故意比最新收到的快照延迟 100ms（2 Tick）渲染，
//      在前后两帧快照之间用 Vector3.Lerp 平滑过渡，消除网络抖动导致的瞬移卡顿。
// ==============================================================================

using System.Collections.Generic;
using Battle;
using BattleClient.Net;
using UnityEngine;

namespace BattleClient.Game
{
    public sealed class BattleGameManager : MonoBehaviour
    {
        private enum ClientPhase
        {
            Disconnected,
            Lobby,
            Matching,
            InBattle,
            GameOver
        }

        private struct PendingInput
        {
            public uint Seq;
            public Vector2 MoveDir;
        }

        private struct TimedSnapshot
        {
            public float RecvTime;
            public S2CWorldSnapshot Snapshot;
        }

        private sealed class PlayerVisual
        {
            public uint PlayerId;
            public GameObject Root;
            public Renderer BodyRenderer;
            public Vector3 TargetPos;
            public Vector3 AimDir = Vector3.forward;
            public int Hp = 100;
            public bool Alive = true;
        }

        [Header("Connection")]
        public string serverHost = "127.0.0.1";
        public int serverPort = 9000;
        public string playerName = "UnityHero";

        [Header("Sync Parameters (Must Match Server Constants.h)")]
        public float playerSpeed = 6.0f;
        public float fixedDt = 0.05f;
        public float playerRadius = 0.5f;
        public float mapSize = 100.0f;
        public float interpolationBackTime = 0.10f;  // 100ms 远端插值缓冲

        private NetworkClient _net;
        private ClientPhase _phase = ClientPhase.Disconnected;
        private string _statusText = "Not connected";

        private uint _myPlayerId;
        private uint _roomId;
        private uint _nextSeq = 1;
        private ulong _latestServerTick;
        private S2CGameOver _gameOverInfo;

        // 本地预测状态
        private Vector2 _predictedPos;
        private Vector2 _reconciledPos;
        private readonly Queue<PendingInput> _pendingInputs = new Queue<PendingInput>();

        // 远端插值快照队列
        private readonly List<TimedSnapshot> _snapshotBuffer = new List<TimedSnapshot>();

        // 场景中的 3D 对象池/映射
        private readonly Dictionary<uint, PlayerVisual> _players = new Dictionary<uint, PlayerVisual>();
        private readonly Dictionary<uint, GameObject> _bullets = new Dictionary<uint, GameObject>();

        private Material _localMat;
        private Material _remoteMat;
        private Material _deadMat;
        private Material _bulletMat;
        private Material _gunMat;

        private void Awake()
        {
            Time.fixedDeltaTime = fixedDt;
            Application.runInBackground = true;  // 双开测试时后台窗口也必须持续运行！

            _net = GetComponent<NetworkClient>();
            if (_net == null)
            {
                _net = gameObject.AddComponent<NetworkClient>();
            }

            _net.OnConnected += HandleConnected;
            _net.OnDisconnected += HandleDisconnected;
            _net.OnPacketReceived += HandlePacket;

            CreateMaterials();
        }

        private void CreateMaterials()
        {
            Shader shader = Shader.Find("Standard");
            if (shader == null) shader = Shader.Find("Sprites/Default");
            _localMat = new Material(shader) { color = new Color(0.2f, 0.65f, 1.0f) };
            _remoteMat = new Material(shader) { color = new Color(0.95f, 0.3f, 0.3f) };
            _deadMat = new Material(shader) { color = new Color(0.35f, 0.35f, 0.35f) };
            _bulletMat = new Material(shader) { color = new Color(1.0f, 0.85f, 0.1f) };
            _gunMat = new Material(shader) { color = Color.white };
        }

        private void HandleConnected()
        {
            _phase = ClientPhase.Lobby;
            _statusText = $"Connected to {serverHost}:{serverPort}";
        }

        private void HandleDisconnected(string reason)
        {
            ClearArenaVisuals();
            _phase = ClientPhase.Disconnected;
            _statusText = "Disconnected: " + reason;
        }

        private void HandlePacket(RawPacket pkt)
        {
            switch (pkt.MsgId)
            {
                case MsgID.S2CMatchSuccess:
                    OnMatchSuccess(S2CMatchSuccess.Parser.ParseFrom(pkt.Body));
                    break;
                case MsgID.S2CWorldSnapshot:
                    OnWorldSnapshot(S2CWorldSnapshot.Parser.ParseFrom(pkt.Body));
                    break;
                case MsgID.S2CGameOver:
                    OnGameOver(S2CGameOver.Parser.ParseFrom(pkt.Body));
                    break;
                case MsgID.S2CPlayerLeft:
                    var left = S2CPlayerLeft.Parser.ParseFrom(pkt.Body);
                    if (_players.TryGetValue(left.PlayerId, out var pv))
                    {
                        Destroy(pv.Root);
                        _players.Remove(left.PlayerId);
                    }
                    _statusText = $"Player {left.PlayerId} left the room";
                    break;
                case MsgID.S2CError:
                    var err = S2CError.Parser.ParseFrom(pkt.Body);
                    _statusText = $"Server Error [{err.Code}]: {err.Message}";
                    if (_phase == ClientPhase.Matching && err.Code != ErrorCode.ErrAlreadyMatching)
                    {
                        _phase = ClientPhase.Lobby;
                    }
                    break;
            }
        }

        private void OnMatchSuccess(S2CMatchSuccess msg)
        {
            ClearArenaVisuals();
            _roomId = msg.RoomId;
            _myPlayerId = msg.YourPlayerId;
            _nextSeq = 1;
            _latestServerTick = 0;
            _gameOverInfo = null;
            _pendingInputs.Clear();
            _snapshotBuffer.Clear();

            foreach (var pi in msg.Players)
            {
                var visual = CreatePlayerVisual(pi.PlayerId, pi.PlayerId == _myPlayerId, pi.SpawnPos);
                _players[pi.PlayerId] = visual;

                if (pi.PlayerId == _myPlayerId)
                {
                    _predictedPos = new Vector2(pi.SpawnPos.X, pi.SpawnPos.Y);
                    _reconciledPos = _predictedPos;
                }
            }

            _phase = ClientPhase.InBattle;
            _statusText = $"In Battle | Room #{_roomId} | Your ID: {_myPlayerId}";
        }

        private void OnWorldSnapshot(S2CWorldSnapshot snap)
        {
            if (_phase != ClientPhase.InBattle) return;

            _latestServerTick = snap.ServerTick;

            // 1. 存入插值缓冲（保留最近 1 秒即可）
            _snapshotBuffer.Add(new TimedSnapshot { RecvTime = Time.time, Snapshot = snap });
            while (_snapshotBuffer.Count > 30)
            {
                _snapshotBuffer.RemoveAt(0);
            }

            // 2. 本地玩家执行回滚重放（Reconciliation）
            foreach (var ps in snap.Players)
            {
                if (!_players.TryGetValue(ps.PlayerId, out var pv)) continue;

                pv.Hp = ps.Hp;
                pv.Alive = ps.Alive;
                if (!ps.Alive)
                {
                    pv.BodyRenderer.material = _deadMat;
                }

                if (ps.PlayerId == _myPlayerId)
                {
                    // 弹出所有服务端已经确认处理的旧输入
                    while (_pendingInputs.Count > 0 && _pendingInputs.Peek().Seq <= ps.LastProcessedSeq)
                    {
                        _pendingInputs.Dequeue();
                    }

                    // 从服务端权威位置出发，重放尚未确认的本地输入
                    Vector2 pos = new Vector2(ps.Pos.X, ps.Pos.Y);
                    foreach (var pending in _pendingInputs)
                    {
                        pos = StepMovement(pos, pending.MoveDir);
                    }
                    _reconciledPos = pos;

                    // 偏差较小时平滑融合，偏差很大（如卡顿后）直接拉回
                    if (Vector2.Distance(_predictedPos, _reconciledPos) > 2.5f)
                    {
                        _predictedPos = _reconciledPos;
                    }
                    else
                    {
                        _predictedPos = Vector2.Lerp(_predictedPos, _reconciledPos, 0.35f);
                    }

                    pv.TargetPos = new Vector3(_predictedPos.x, 1.0f, _predictedPos.y);
                }
            }
        }

        private void OnGameOver(S2CGameOver over)
        {
            _gameOverInfo = over;
            _phase = ClientPhase.GameOver;
            _statusText = over.WinnerId == _myPlayerId
                ? "VICTORY!"
                : (over.WinnerId == 0 ? "DRAW!" : $"DEFEAT (Winner: {over.WinnerId})");
        }

        private void FixedUpdate()
        {
            if (_phase != ClientPhase.InBattle) return;
            if (!_players.TryGetValue(_myPlayerId, out var me) || !me.Alive) return;

            // 1. 采集 WASD 移动输入
            float mx = Input.GetAxisRaw("Horizontal");
            float mz = Input.GetAxisRaw("Vertical");
            Vector2 moveDir = new Vector2(mx, mz);
            if (moveDir.sqrMagnitude > 1.0f)
            {
                moveDir.Normalize();
            }

            // 2. 采集鼠标在 y=0 地面上的瞄准方向
            Vector2 aimDir = new Vector2(me.AimDir.x, me.AimDir.z);
            if (Camera.main != null)
            {
                Ray ray = Camera.main.ScreenPointToRay(Input.mousePosition);
                Plane ground = new Plane(Vector3.up, Vector3.zero);
                if (ground.Raycast(ray, out float enter))
                {
                    Vector3 hit = ray.GetPoint(enter);
                    Vector2 delta = new Vector2(hit.x - _predictedPos.x, hit.z - _predictedPos.y);
                    if (delta.sqrMagnitude > 1e-4f)
                    {
                        aimDir = delta.normalized;
                        me.AimDir = new Vector3(aimDir.x, 0f, aimDir.y);
                    }
                }
            }

            bool isFire = Input.GetMouseButton(0);
            uint seq = _nextSeq++;

            // 3. 发送输入给权威服务端
            var req = new C2SPlayerInput
            {
                Seq = seq,
                MoveDir = new Battle.Vec2 { X = moveDir.x, Y = moveDir.y },
                AimDir = new Battle.Vec2 { X = aimDir.x, Y = aimDir.y },
                IsFire = isFire
            };
            _net.Send(MsgID.C2SPlayerInput, req);

            // 4. 本地前端预测一步，并记录到 pendingInputs 等待后续校验
            _pendingInputs.Enqueue(new PendingInput { Seq = seq, MoveDir = moveDir });
            _predictedPos = StepMovement(_predictedPos, moveDir);
            me.TargetPos = new Vector3(_predictedPos.x, 1.0f, _predictedPos.y);
        }

        private void Update()
        {
            if (_phase != ClientPhase.InBattle && _phase != ClientPhase.GameOver) return;

            // 1. 本地玩家平滑跟手 + 摄像机柔和跟随
            if (_players.TryGetValue(_myPlayerId, out var me))
            {
                me.Root.transform.position = Vector3.Lerp(
                    me.Root.transform.position, me.TargetPos, Time.deltaTime * 22f);
                if (me.AimDir.sqrMagnitude > 1e-4f)
                {
                    me.Root.transform.rotation = Quaternion.LookRotation(me.AimDir, Vector3.up);
                }

                if (Camera.main != null)
                {
                    Vector3 camTarget = new Vector3(me.Root.transform.position.x, 26f, me.Root.transform.position.z - 16f);
                    Camera.main.transform.position = Vector3.Lerp(
                        Camera.main.transform.position, camTarget, Time.deltaTime * 8f);
                    Camera.main.transform.LookAt(me.Root.transform.position);
                }
            }

            // 2. 远端玩家与子弹执行 100ms 快照插值
            UpdateRemoteInterpolation();
        }

        private void UpdateRemoteInterpolation()
        {
            if (_snapshotBuffer.Count == 0) return;

            float renderTime = Time.time - interpolationBackTime;

            // 找到夹住 renderTime 的两帧快照 [a, b]
            int bIdx = -1;
            for (int i = 0; i < _snapshotBuffer.Count; i++)
            {
                if (_snapshotBuffer[i].RecvTime >= renderTime)
                {
                    bIdx = i;
                    break;
                }
            }

            TimedSnapshot snapA, snapB;
            float t;
            if (bIdx == 0)
            {
                snapA = snapB = _snapshotBuffer[0];
                t = 0f;
            }
            else if (bIdx == -1)
            {
                snapA = snapB = _snapshotBuffer[_snapshotBuffer.Count - 1];
                t = 1f;
            }
            else
            {
                snapA = _snapshotBuffer[bIdx - 1];
                snapB = _snapshotBuffer[bIdx];
                float span = snapB.RecvTime - snapA.RecvTime;
                t = span > 1e-4f ? Mathf.Clamp01((renderTime - snapA.RecvTime) / span) : 1f;
            }

            // 插值远端玩家位置与朝向
            foreach (var pb in snapB.Snapshot.Players)
            {
                if (pb.PlayerId == _myPlayerId) continue;
                if (!_players.TryGetValue(pb.PlayerId, out var pv)) continue;

                Vector3 posB = new Vector3(pb.Pos.X, 1.0f, pb.Pos.Y);
                Vector3 posA = posB;
                foreach (var pa in snapA.Snapshot.Players)
                {
                    if (pa.PlayerId == pb.PlayerId)
                    {
                        posA = new Vector3(pa.Pos.X, 1.0f, pa.Pos.Y);
                        break;
                    }
                }
                pv.Root.transform.position = Vector3.Lerp(posA, posB, t);

                Vector3 aim = new Vector3(pb.AimDir.X, 0f, pb.AimDir.Y);
                if (aim.sqrMagnitude > 1e-4f)
                {
                    pv.Root.transform.rotation = Quaternion.LookRotation(aim, Vector3.up);
                }
            }

            // 同步并插值子弹
            var activeBulletIds = new HashSet<uint>();
            foreach (var bb in snapB.Snapshot.Bullets)
            {
                activeBulletIds.Add(bb.BulletId);
                if (!_bullets.TryGetValue(bb.BulletId, out var bulletGo))
                {
                    bulletGo = GameObject.CreatePrimitive(PrimitiveType.Sphere);
                    bulletGo.name = $"Bullet_{bb.BulletId}";
                    bulletGo.transform.localScale = Vector3.one * 0.35f;
                    bulletGo.GetComponent<Renderer>().material = _bulletMat;
                    Destroy(bulletGo.GetComponent<Collider>());
                    _bullets[bb.BulletId] = bulletGo;
                }

                Vector3 posB = new Vector3(bb.Pos.X, 1.0f, bb.Pos.Y);
                Vector3 posA = posB;
                foreach (var ba in snapA.Snapshot.Bullets)
                {
                    if (ba.BulletId == bb.BulletId)
                    {
                        posA = new Vector3(ba.Pos.X, 1.0f, ba.Pos.Y);
                        break;
                    }
                }
                bulletGo.transform.position = Vector3.Lerp(posA, posB, t);
            }

            // 清理已消失的子弹对象
            var toRemove = new List<uint>();
            foreach (var kv in _bullets)
            {
                if (!activeBulletIds.Contains(kv.Key))
                {
                    Destroy(kv.Value);
                    toRemove.Add(kv.Key);
                }
            }
            foreach (uint id in toRemove)
            {
                _bullets.Remove(id);
            }
        }

        private Vector2 StepMovement(Vector2 pos, Vector2 moveDir)
        {
            Vector2 next = pos + moveDir * (playerSpeed * fixedDt);
            next.x = Mathf.Clamp(next.x, playerRadius, mapSize - playerRadius);
            next.y = Mathf.Clamp(next.y, playerRadius, mapSize - playerRadius);
            return next;
        }

        private PlayerVisual CreatePlayerVisual(uint pid, bool isLocal, Battle.Vec2 spawn)
        {
            var root = GameObject.CreatePrimitive(PrimitiveType.Capsule);
            root.name = isLocal ? $"LocalPlayer_{pid}" : $"RemotePlayer_{pid}";
            root.transform.position = new Vector3(spawn.X, 1.0f, spawn.Y);
            Destroy(root.GetComponent<Collider>());

            var bodyRenderer = root.GetComponent<Renderer>();
            bodyRenderer.material = isLocal ? _localMat : _remoteMat;

            // 添加一个白色“枪管”指示朝向
            var gun = GameObject.CreatePrimitive(PrimitiveType.Cube);
            gun.transform.SetParent(root.transform, false);
            gun.transform.localPosition = new Vector3(0f, 0.15f, 0.55f);
            gun.transform.localScale = new Vector3(0.2f, 0.2f, 0.8f);
            gun.GetComponent<Renderer>().material = _gunMat;
            Destroy(gun.GetComponent<Collider>());

            return new PlayerVisual
            {
                PlayerId = pid,
                Root = root,
                BodyRenderer = bodyRenderer,
                TargetPos = root.transform.position
            };
        }

        private void ClearArenaVisuals()
        {
            foreach (var kv in _players)
            {
                if (kv.Value.Root != null) Destroy(kv.Value.Root);
            }
            _players.Clear();

            foreach (var kv in _bullets)
            {
                if (kv.Value != null) Destroy(kv.Value);
            }
            _bullets.Clear();
        }

        private void OnGUI()
        {
            GUILayout.BeginArea(new Rect(14, 14, 340, 260), GUI.skin.box);
            GUILayout.Label($"<b>BattleServer Client</b>  |  RTT: {_net.LastRttMs} ms");
            GUILayout.Label(_statusText);

            if (_phase == ClientPhase.Disconnected)
            {
                GUILayout.BeginHorizontal();
                GUILayout.Label("Host:", GUILayout.Width(45));
                serverHost = GUILayout.TextField(serverHost);
                GUILayout.Label("Port:", GUILayout.Width(38));
                string portStr = GUILayout.TextField(serverPort.ToString(), GUILayout.Width(60));
                int.TryParse(portStr, out serverPort);
                GUILayout.EndHorizontal();

                GUILayout.BeginHorizontal();
                GUILayout.Label("Name:", GUILayout.Width(45));
                playerName = GUILayout.TextField(playerName);
                GUILayout.EndHorizontal();

                if (GUILayout.Button("Connect", GUILayout.Height(30)))
                {
                    _statusText = "Connecting...";
                    _net.Connect(serverHost, serverPort);
                }
            }
            else if (_phase == ClientPhase.Lobby)
            {
                if (GUILayout.Button("Join Match (1v1)", GUILayout.Height(32)))
                {
                    _net.Send(MsgID.C2SJoinMatch, new C2SJoinMatch { PlayerName = playerName });
                    _phase = ClientPhase.Matching;
                    _statusText = "Matching... waiting for opponent";
                }
                if (GUILayout.Button("Disconnect"))
                {
                    _net.Disconnect();
                    _phase = ClientPhase.Disconnected;
                }
            }
            else if (_phase == ClientPhase.Matching)
            {
                if (GUILayout.Button("Cancel Match", GUILayout.Height(32)))
                {
                    _net.Send(MsgID.C2SCancelMatch, new C2SCancelMatch());
                    _phase = ClientPhase.Lobby;
                    _statusText = "Match cancelled";
                }
            }
            else if (_phase == ClientPhase.InBattle || _phase == ClientPhase.GameOver)
            {
                GUILayout.Label($"Server Tick: {_latestServerTick}");
                foreach (var kv in _players)
                {
                    string tag = kv.Key == _myPlayerId ? "(You)" : "(Opp)";
                    GUILayout.Label($"Player {kv.Key} {tag}: HP = {kv.Value.Hp} {(kv.Value.Alive ? "" : "[DEAD]")}");
                }
                GUILayout.Label("Controls: WASD Move | Mouse Aim | LMB Fire");

                if (_phase == ClientPhase.GameOver && _gameOverInfo != null)
                {
                    GUILayout.Space(6);
                    GUILayout.Label($"<b>Reason: {_gameOverInfo.Reason} | Ticks: {_gameOverInfo.TotalTicks}</b>");
                    if (GUILayout.Button("Play Again (Join Match)", GUILayout.Height(30)))
                    {
                        _net.Send(MsgID.C2SJoinMatch, new C2SJoinMatch { PlayerName = playerName });
                        _phase = ClientPhase.Matching;
                        _statusText = "Matching... waiting for opponent";
                    }
                }
            }

            GUILayout.EndArea();
        }
    }
}
