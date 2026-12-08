// ==============================================================================
// BattleSceneSetup.cs —— Unity Editor 一键搭建场景与工程配置脚本
//
// 使用方式：
//   - 在 Unity 菜单栏点击：BattleServer -> Setup Battle Scene
//   - 或通过命令行 -batchmode -executeMethod BattleClient.Editor.BattleSceneSetup.SetupFromBatchmode
// ==============================================================================

using BattleClient.Game;
using BattleClient.Net;
using UnityEditor;
using UnityEditor.SceneManagement;
using UnityEngine;

namespace BattleClient.Editor
{
    [InitializeOnLoad]
    public static class BattleSceneSetup
    {
        private const string ScenePath = "Assets/Scenes/BattleScene.unity";

        static BattleSceneSetup()
        {
            EditorApplication.delayCall += () =>
            {
                if (Application.isBatchMode || EditorApplication.isPlayingOrWillChangePlaymode)
                {
                    return;
                }
                var active = EditorSceneManager.GetActiveScene();
                if (string.IsNullOrEmpty(active.path) && !active.isDirty &&
                    System.IO.File.Exists(ScenePath))
                {
                    EditorSceneManager.OpenScene(ScenePath);
                }
            };
        }

        [MenuItem("BattleServer/Setup Battle Scene")]
        public static void Setup()
        {
            // 1. 工程级配置：后台保持运行（双开必须）+ 固定物理步长 0.05s (20Hz)
            PlayerSettings.runInBackground = true;
            Time.fixedDeltaTime = 0.05f;

            // 2. 创建干净的新场景
            var scene = EditorSceneManager.NewScene(NewSceneSetup.DefaultGameObjects, NewSceneMode.Single);

            // 配置主摄像机为俯视角
            if (Camera.main != null)
            {
                Camera.main.transform.position = new Vector3(50f, 35f, 25f);
                Camera.main.transform.LookAt(new Vector3(50f, 0f, 50f));
            }

            // 3. 创建 [0, 100] x [0, 100] 竞技场地板
            var floor = GameObject.CreatePrimitive(PrimitiveType.Plane);
            floor.name = "ArenaFloor";
            floor.transform.position = new Vector3(50f, 0f, 50f);
            floor.transform.localScale = new Vector3(10f, 1f, 10f);  // Unity Plane 默认 10x10
            var floorMat = new Material(Shader.Find("Standard"))
            {
                color = new Color(0.18f, 0.25f, 0.22f)
            };
            AssetDatabase.CreateAsset(floorMat, "Assets/Scenes/ArenaFloor.mat");
            floor.GetComponent<Renderer>().sharedMaterial = floorMat;

            // 4. 创建四周边界围墙，直观标出 [0,100] 战斗范围
            var wallMat = new Material(Shader.Find("Standard"))
            {
                color = new Color(0.32f, 0.34f, 0.38f)
            };
            AssetDatabase.CreateAsset(wallMat, "Assets/Scenes/ArenaWall.mat");

            CreateWall("Wall_North", new Vector3(50f, 1f, 100.5f), new Vector3(102f, 2f, 1f), wallMat);
            CreateWall("Wall_South", new Vector3(50f, 1f, -0.5f), new Vector3(102f, 2f, 1f), wallMat);
            CreateWall("Wall_East", new Vector3(100.5f, 1f, 50f), new Vector3(1f, 2f, 100f), wallMat);
            CreateWall("Wall_West", new Vector3(-0.5f, 1f, 50f), new Vector3(1f, 2f, 100f), wallMat);

            // 5. 挂载网络与战斗管理器
            var root = new GameObject("GameRoot");
            root.AddComponent<NetworkClient>();
            root.AddComponent<BattleGameManager>();

            // 6. 保存场景并设为主构建场景
            EditorSceneManager.SaveScene(scene, ScenePath);
            EditorBuildSettings.scenes = new[]
            {
                new EditorBuildSettingsScene(ScenePath, true)
            };
            AssetDatabase.SaveAssets();
            Debug.Log("[BattleSceneSetup] Scene and settings configured at " + ScenePath);
        }

        public static void SetupFromBatchmode()
        {
            Setup();
        }

        private static void CreateWall(string name, Vector3 pos, Vector3 scale, Material mat)
        {
            var wall = GameObject.CreatePrimitive(PrimitiveType.Cube);
            wall.name = name;
            wall.transform.position = pos;
            wall.transform.localScale = scale;
            wall.GetComponent<Renderer>().sharedMaterial = mat;
        }
    }
}
