// 离线测试：时间轴求值、JSON 解析、预设往返、命名清洗。
// 直接包含插件源文件以便访问内部匿名命名空间的函数；不需要游戏。
#include "../src/GakuLTM.cpp"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <cmath>

namespace
{
	int g_failures = 0;
	int g_checks = 0;

	void Check(bool condition, const char* name)
	{
		++g_checks;
		if (condition) return;
		++g_failures;
		printf("FAIL  %s\n", name);
	}

	bool Near(float a, float b, float epsilon = 1e-4f) { return fabsf(a - b) <= epsilon; }
	bool Near(const Vec3& a, const Vec3& b, float epsilon = 1e-4f)
	{
		return Near(a.x, b.x, epsilon) && Near(a.y, b.y, epsilon) && Near(a.z, b.z, epsilon);
	}
	bool Near(const Quat& a, const Quat& b, float epsilon = 1e-4f)
	{
		const float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
		return fabsf(fabsf(dot) - 1.0f) <= epsilon;
	}

	void TestJson()
	{
		Json value;
		Check(ParseJson("{\"a\":1,\"b\":[true,false,\"x\"],\"c\":{\"d\":2.5}}", value), "json parse object");
		Check(value.kind == Json::Object, "json root object");
		const Json* a = value.Get("a");
		Check(a && Near(static_cast<float>(a->Num()), 1.0f), "json number");
		const Json* b = value.Get("b");
		Check(b && b->kind == Json::Array && b->array.size() == 3, "json array");
		Check(b && b->array[0].AsBool(false), "json true");
		Check(b && b->array[2].Str() == "x", "json string");
		const Json* c = value.Get("c");
		Check(c && c->Get("d") && Near(static_cast<float>(c->Get("d")->Num()), 2.5f), "json nested");

		Json bad;
		Check(!ParseJson("{\"a\":", bad), "json rejects truncated");
		Check(!ParseJson("not json", bad), "json rejects garbage");

		Check(JsonEscape("a\"b\\c\nd") == "a\\\"b\\\\c\\nd", "json escape");
		Check(JsonNumber(1.5) == "1.5", "json number format");
		Check(JsonNumber(std::nan("")) == "0", "json number rejects nan");
	}

	void TestQuaternion()
	{
		const Quat identity = EulerToQuat(Vec3{ 0, 0, 0 });
		Check(Near(identity, Quat{ 0, 0, 0, 1 }), "euler zero is identity");

		const Quat yaw90 = EulerToQuat(Vec3{ 0, 90, 0 });
		Check(Near(yaw90, Quat{ 0, 0.7071068f, 0, 0.7071068f }), "euler yaw 90");

		const Quat pitch45 = EulerToQuat(Vec3{ 45, 0, 0 });
		Check(Near(pitch45, Quat{ 0.3826834f, 0, 0, 0.9238795f }), "euler pitch 45");

		const Quat midpoint = Slerp(Quat{ 0, 0, 0, 1 }, yaw90, 0.5f);
		const Quat expected45 = EulerToQuat(Vec3{ 0, 45, 0 });
		Check(Near(midpoint, expected45), "slerp half of 90 yaw");
	}

	Track MakeTrack()
	{
		Track track;
		track.id = 42;
		track.name = "Spot Light";
		track.path = "Stage/Lights/Spot Light";
		track.color = Color{ 1.0f, 0.5f, 0.25f, 1.0f };
		track.intensity = 2.5f;
		track.range = 12.0f;
		track.angle = 40.0f;
		track.keys.push_back(Key{ 0.0, true, Vec3{ 0, 8, -6 }, Vec3{ 30, 0, 0 } });
		track.keys.push_back(Key{ 10.0, false, Vec3{ 6, 9, -4 }, Vec3{ 10, 90, 0 } });
		return track;
	}

	void TestSampling()
	{
		const Track track = MakeTrack();
		Pose pose;
		Check(SampleTrack(track, -5.0, pose), "sample before first");
		Check(Near(pose.position, Vec3{ 0, 8, -6 }), "sample clamps start position");
		Check(pose.enabled, "sample clamps start enabled");

		Check(SampleTrack(track, 20.0, pose), "sample after last");
		Check(Near(pose.position, Vec3{ 6, 9, -4 }), "sample clamps end position");
		Check(!pose.enabled, "sample clamps end enabled");

		Check(SampleTrack(track, 5.0, pose), "sample midpoint");
		Check(Near(pose.position, Vec3{ 3, 8.5f, -5 }), "sample midpoint position");
		{
			const Quat start = EulerToQuat(Vec3{ 30, 0, 0 });
			const Quat end = EulerToQuat(Vec3{ 10, 90, 0 });
			const float dotStart = fabsf(pose.rotation.x * start.x + pose.rotation.y * start.y + pose.rotation.z * start.z + pose.rotation.w * start.w);
			const float dotEnd = fabsf(pose.rotation.x * end.x + pose.rotation.y * end.y + pose.rotation.z * end.z + pose.rotation.w * end.w);
			Check(fabsf(dotStart - dotEnd) < 1e-4f, "sample midpoint rotation is angular halfway");
			Check(dotStart < 1.0f && dotEnd < 1.0f, "sample midpoint rotation between keys");
		}
		Check(pose.enabled, "sample midpoint uses left enabled");

		// 颜色/亮度关键帧插值
		Track lit = MakeTrack();
		lit.keys[0].color = Color{ 1.0f, 0.0f, 0.0f, 1.0f };
		lit.keys[0].intensity = 2.0f;
		lit.keys[1].color = Color{ 0.0f, 0.0f, 1.0f, 1.0f };
		lit.keys[1].intensity = 6.0f;
		Check(SampleTrack(lit, 5.0, pose), "sample lit midpoint");
		Check(pose.hasColor, "sample lit has color");
		Check(Near(pose.intensity, 4.0f), "sample lit intensity midpoint");
		Check(Near(pose.color.r, 0.5f) && Near(pose.color.b, 0.5f), "sample lit color midpoint");
		Check(SampleTrack(lit, 0.0, pose) && Near(pose.intensity, 2.0f), "sample lit start intensity");

		Track single = track;
		single.keys.resize(1);
		Check(SampleTrack(single, 3.0, pose), "sample single key");
		Check(Near(pose.position, Vec3{ 0, 8, -6 }), "sample single key position");

		Track empty = track;
		empty.keys.clear();
		Check(!SampleTrack(empty, 0.0, pose), "sample empty track");

		// 最短路径：0° → 350° 应该走 -10°，而不是 +350°
		Track wrap;
		wrap.keys.push_back(Key{ 0, true, Vec3{}, Vec3{ 0, 0, 0 } });
		wrap.keys.push_back(Key{ 1, true, Vec3{}, Vec3{ 0, 350, 0 } });
		Check(SampleTrack(wrap, 0.5, pose), "sample wrap");
		const Quat expected = EulerToQuat(Vec3{ 0, 355, 0 });
		Check(Near(pose.rotation, expected), "sample shortest arc over 360");
	}

	void TestTracksJsonRoundTrip()
	{
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_tracks.clear();
			g_tracks.push_back(MakeTrack());
			g_follow = true;
		}
		const std::string payload = [&] {
			std::lock_guard<std::mutex> lock(g_mutex);
			return TracksToJsonLocked();
		}();

		Json parsed;
		Check(ParseJson(payload, parsed), "tracks json parse");
		std::vector<Track> tracks;
		bool follow = false;
		Check(TracksFromJson(parsed, tracks, follow), "tracks from json");
		Check(follow, "tracks follow");
		Check(tracks.size() == 1, "tracks count");
		Check(tracks[0].name == "Spot Light", "tracks name");
		Check(tracks[0].keys.size() == 2, "tracks keys");
		Check(Near(tracks[0].intensity, 2.5f), "tracks intensity");
		Check(Near(tracks[0].color.g, 0.5f), "tracks color");
		Check(Near(tracks[0].keys[1].position.x, 6.0f), "tracks key position");
		Check(!tracks[0].keys[1].enabled, "tracks key enabled");

		// 非法数据被拒绝
		Json invalid;
		Check(ParseJson("{\"tracks\":\"nope\"}", invalid), "invalid json parses");
		std::vector<Track> rejected;
		bool rejectedFollow = true;
		Check(!TracksFromJson(invalid, rejected, rejectedFollow), "invalid tracks rejected");

		// 关键帧乱序也应收敛为升序
		Json unordered;
		const std::string unorderedPayload =
			"{\"follow\":false,\"tracks\":[{\"name\":\"L\",\"keys\":["
			"{\"t\":5,\"pos\":[0,0,0],\"rot\":[0,0,0]},"
			"{\"t\":1,\"pos\":[1,0,0],\"rot\":[0,0,0]}]}]}";
		Check(ParseJson(unorderedPayload, unordered), "unordered json");
		std::vector<Track> sorted;
		bool sortedFollow = true;
		Check(TracksFromJson(unordered, sorted, sortedFollow), "unordered tracks accepted");
		Check(sorted.size() == 1 && sorted[0].keys.size() == 2, "unordered keys count");
		Check(sorted[0].keys[0].time == 1.0 && sorted[0].keys[1].time == 5.0, "keys sorted ascending");

		std::lock_guard<std::mutex> lock(g_mutex);
		g_tracks.clear();
		g_follow = false;
	}

	void TestNames()
	{
		Check(SanitizeName("副歌 / 爆闪") == "副歌 _ 爆闪", "sanitize slash");
		Check(SanitizeName("..hidden") == "hidden", "sanitize leading dots");
		Check(SanitizeName("  a  ") == "a", "sanitize spaces");
		Check(SanitizeName("").empty(), "sanitize empty");
	}

	std::string CallPanel(const std::string& request, GakuStatus& status)
	{
		std::vector<char> buffer(256 * 1024, 0);
		uint32_t required = 0;
		status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &required);
		if (status != GAKU_OK) return {};
		return std::string(buffer.data());
	}

	void TestPanelProtocol()
	{
		GakuStatus status = GAKU_OK;
		const std::string state = CallPanel("{\"v\":1,\"id\":7,\"type\":\"request\",\"method\":\"lighting.state\",\"params\":{}}", status);
		Check(status == GAKU_OK, "panel state status");
		Json parsed;
		Check(ParseJson(state, parsed), "panel state json");
		Check(parsed.Get("v") && parsed.Get("v")->Num() == 1, "panel envelope version");
		Check(parsed.Get("type") && parsed.Get("type")->Str() == "response", "panel envelope type");
		Check(parsed.Get("id") && parsed.Get("id")->Num() == 7, "panel envelope id");
		Check(parsed.Get("ok") && parsed.Get("ok")->AsBool(false), "panel envelope ok");
		Check(parsed.Get("result") != nullptr, "panel state result");

		const std::string setRequest =
			"{\"v\":1,\"id\":8,\"type\":\"request\",\"method\":\"lighting.tracks.set\",\"params\":"
			"{\"follow\":true,\"tracks\":[{\"id\":42,\"name\":\"Spot Light\",\"path\":\"Stage/Lights/Spot Light\","
			"\"enabled\":true,\"color\":[1,0.5,0.25],\"intensity\":2.5,\"range\":12,\"angle\":40,"
			"\"keys\":[{\"t\":0,\"en\":true,\"pos\":[0,8,-6],\"rot\":[30,0,0]}]}]}}";
		const std::string setResponse = CallPanel(setRequest, status);
		Check(status == GAKU_OK, "panel tracks set status");
		Json setJson;
		Check(ParseJson(setResponse, setJson) && setJson.Get("ok") && setJson.Get("ok")->AsBool(false), "panel tracks set ok");

		const std::string getResponse = CallPanel("{\"v\":1,\"id\":9,\"type\":\"request\",\"method\":\"lighting.tracks.get\",\"params\":{}}", status);
		Json getJson;
		Check(ParseJson(getResponse, getJson), "panel tracks get json");
		const Json* result = getJson.Get("result");
		Check(result && result->Get("follow") && result->Get("follow")->AsBool(false), "panel tracks get follow");
		const Json* tracks = result ? result->Get("tracks") : nullptr;
		Check(tracks && tracks->kind == Json::Array && tracks->array.size() == 1, "panel tracks get count");
		if (tracks && tracks->array.size() == 1)
		{
			const Json& track = tracks->array[0];
			Check(track.Get("name") && track.Get("name")->Str() == "Spot Light", "panel tracks get name");
			Check(track.Get("keys") && track.Get("keys")->array.size() == 1, "panel tracks get keys");
		}

		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_tracks.clear();
			g_follow = false;
		}
		const std::string resetResponse = CallPanel("{\"v\":1,\"id\":10,\"type\":\"request\",\"method\":\"lighting.reset\",\"params\":{}}", status);
		Json resetJson;
		Check(ParseJson(resetResponse, resetJson) && resetJson.Get("ok") && resetJson.Get("ok")->AsBool(false), "panel reset ok");

		const std::string unknown = CallPanel("{\"v\":1,\"id\":11,\"type\":\"request\",\"method\":\"nope\",\"params\":{}}", status);
		Json unknownJson;
		Check(ParseJson(unknown, unknownJson), "panel unknown json");
		Check(unknownJson.Get("ok") && !unknownJson.Get("ok")->AsBool(true), "panel unknown not ok");
		Check(unknownJson.Get("error") && unknownJson.Get("error")->Get("code") &&
			unknownJson.Get("error")->Get("code")->Str() == "unknown_method", "panel unknown code");

		// 缓冲区不足时必须返回 GAKU_E_SIZE 并给出 requiredBytes
		char small[16]{};
		uint32_t required = 0;
		const GakuStatus smallStatus = WebHandleMessage(nullptr,
			"{\"v\":1,\"id\":12,\"type\":\"request\",\"method\":\"lighting.state\",\"params\":{}}",
			sizeof(small), small, &required);
		Check(smallStatus == GAKU_E_SIZE && required > sizeof(small), "panel small buffer reports size");
	}

	void TestPresets()
	{
		const std::filesystem::path dir = std::filesystem::absolute("build/test-presets");
		std::error_code error;
		std::filesystem::create_directories(dir, error);
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_presetDir = dir.wstring();
			g_tracks.clear();
			g_tracks.push_back(MakeTrack());
			g_follow = true;
		}
		GakuStatus status = GAKU_OK;
		const std::string save = CallPanel("{\"v\":1,\"id\":20,\"type\":\"request\",\"method\":\"lighting.preset.save\",\"params\":{\"name\":\"测试预设\"}}", status);
		Json saveJson;
		Check(ParseJson(save, saveJson) && saveJson.Get("ok") && saveJson.Get("ok")->AsBool(false), "preset save ok");

		const std::string list = CallPanel("{\"v\":1,\"id\":21,\"type\":\"request\",\"method\":\"lighting.presets\",\"params\":{}}", status);
		Json listJson;
		Check(ParseJson(list, listJson), "preset list json");
		const Json* items = listJson.Get("result") ? listJson.Get("result")->Get("items") : nullptr;
		Check(items && items->kind == Json::Array && items->array.size() == 1, "preset list count");
		Check(items && items->array.size() == 1 && items->array[0].Get("name") &&
			items->array[0].Get("name")->Str() == "测试预设", "preset list name");

		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_tracks.clear();
			g_follow = false;
		}
		const std::string load = CallPanel("{\"v\":1,\"id\":22,\"type\":\"request\",\"method\":\"lighting.preset.load\",\"params\":{\"name\":\"测试预设\"}}", status);
		Json loadJson;
		Check(ParseJson(load, loadJson) && loadJson.Get("ok") && loadJson.Get("ok")->AsBool(false), "preset load ok");
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			Check(g_tracks.size() == 1 && g_tracks[0].name == "Spot Light", "preset load model");
			Check(g_follow, "preset load follow");
		}

		const std::string remove = CallPanel("{\"v\":1,\"id\":23,\"type\":\"request\",\"method\":\"lighting.preset.delete\",\"params\":{\"name\":\"测试预设\"}}", status);
		Json removeJson;
		Check(ParseJson(remove, removeJson) && removeJson.Get("ok") && removeJson.Get("ok")->AsBool(false), "preset delete ok");
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_tracks.clear();
			g_follow = false;
			g_presetDir.clear();
		}
	}

	void TestCreateProtocol()
	{
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_createQueue.clear();
			g_moveQueue.clear();
			g_deleteQueue.clear();
			g_createdIds.clear();
			g_createSerial = 0;
		}
		GakuStatus status = GAKU_OK;
		const std::string create = CallPanel(
			"{\"v\":1,\"id\":30,\"type\":\"request\",\"method\":\"lighting.create\",\"params\":"
			"{\"kind\":\"spot\",\"color\":[1,0.9,0.7],\"intensity\":3,\"range\":16,\"angle\":45,\"atCamera\":true}}",
			status);
		Json createJson;
		Check(ParseJson(create, createJson), "create response json");
		Check(createJson.Get("ok") && createJson.Get("ok")->AsBool(false), "create ok");
		const Json* createResult = createJson.Get("result");
		Check(createResult && createResult->Get("name"), "create returns name");
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			Check(g_createQueue.size() == 1, "create queued");
			if (!g_createQueue.empty())
			{
				Check(Near(g_createQueue[0].intensity, 3.0f), "create intensity");
				Check(g_createQueue[0].templateId == 0, "create template optional");
			}
			g_createQueue.clear();
		}

		const std::string move = CallPanel(
			"{\"v\":1,\"id\":31,\"type\":\"request\",\"method\":\"lighting.move\",\"params\":{\"id\":42,\"pos\":[1.5,2,3]}}",
			status);
		Json moveJson;
		Check(ParseJson(move, moveJson) && moveJson.Get("ok") && moveJson.Get("ok")->AsBool(false), "move ok");
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			Check(g_moveQueue.size() == 1, "move queued");
			Check(g_moveQueue.size() == 1 && Near(g_moveQueue[0].position.x, 1.5f), "move position");
			g_moveQueue.clear();
		}

		const std::string remove = CallPanel(
			"{\"v\":1,\"id\":32,\"type\":\"request\",\"method\":\"lighting.delete\",\"params\":{\"id\":12345}}",
			status);
		Json removeJson;
		Check(ParseJson(remove, removeJson), "delete response json");
		Check(removeJson.Get("ok") && !removeJson.Get("ok")->AsBool(true), "delete non-created rejected");
		Check(removeJson.Get("error") && removeJson.Get("error")->Get("code") &&
			removeJson.Get("error")->Get("code")->Str() == "not_created", "delete non-created error code");

		{
			std::lock_guard<std::mutex> lock(g_mutex);
			LightInfo info;
			info.id = 777;
			info.name = "GakuLTM Light 01";
			info.path = "GakuLTM Light 01";
			g_lights.push_back(info);
			g_createdIds.insert(777);
		}
		const std::string lights = CallPanel(
			"{\"v\":1,\"id\":33,\"type\":\"request\",\"method\":\"lighting.lights\",\"params\":{}}",
			status);
		Json lightsJson;
		Check(ParseJson(lights, lightsJson), "lights response json");
		const Json* lightArray = lightsJson.Get("result") ? lightsJson.Get("result")->Get("lights") : nullptr;
		Check(lightArray && lightArray->kind == Json::Array && lightArray->array.size() == 1, "lights list count");
		if (lightArray && lightArray->array.size() == 1)
		{
			const Json& entry = lightArray->array[0];
			Check(entry.Get("created") && entry.Get("created")->AsBool(false), "lights list created flag");
			Check(entry.Get("name") && entry.Get("name")->Str() == "GakuLTM Light 01", "lights list name");
		}

		const std::string state = CallPanel(
			"{\"v\":1,\"id\":34,\"type\":\"request\",\"method\":\"lighting.state\",\"params\":{}}",
			status);
		Json stateJson;
		Check(ParseJson(state, stateJson), "state json");
		Check(stateJson.Get("result") && stateJson.Get("result")->Get("canCreate"), "state reports canCreate");

		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_lights.clear();
			g_createdIds.clear();
		}
	}

	void TestCameraProtocol()
	{
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_camera = CameraInfo{};
			g_camera.found = true;
			g_camera.position = Vec3{ 1.5f, 2.5f, -20.0f };
			g_camera.euler = Vec3{ 10.0f, 25.0f, 0.0f };
			g_camera.fov = 42.0f;
			g_moveQueue.clear();
		}
		GakuStatus status = GAKU_OK;
		const std::string camera = CallPanel(
			"{\"v\":1,\"id\":40,\"type\":\"request\",\"method\":\"lighting.camera\",\"params\":{}}",
			status);
		Json cameraJson;
		Check(ParseJson(camera, cameraJson), "camera json");
		const Json* result = cameraJson.Get("result");
		Check(result && result->Get("found") && result->Get("found")->AsBool(false), "camera found");
		Check(result && result->Get("pos") && result->Get("pos")->array.size() == 3 &&
			Near(static_cast<float>(result->Get("pos")->array[2].Num()), -20.0f), "camera position");
		Check(result && result->Get("rot") && result->Get("rot")->array.size() == 3 &&
			Near(static_cast<float>(result->Get("rot")->array[1].Num()), 25.0f), "camera rotation");
		Check(result && result->Get("fov") && Near(static_cast<float>(result->Get("fov")->Num()), 42.0f), "camera fov");

		// 带朝向的移动
		const std::string move = CallPanel(
			"{\"v\":1,\"id\":41,\"type\":\"request\",\"method\":\"lighting.move\",\"params\":"
			"{\"id\":42,\"pos\":[0,1,2],\"rot\":[10,20,30]}}",
			status);
		Json moveJson;
		Check(ParseJson(move, moveJson) && moveJson.Get("ok") && moveJson.Get("ok")->AsBool(false), "move with rotation ok");
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			Check(g_moveQueue.size() == 1, "move with rotation queued");
			Check(g_moveQueue.size() == 1 && g_moveQueue[0].hasRotation, "move has rotation");
			Check(g_moveQueue.size() == 1 && Near(g_moveQueue[0].rotation.y, 20.0f), "move rotation value");
			g_moveQueue.clear();
			g_camera = CameraInfo{};
		}
	}

	void TestMarkersActorProtocol()
	{
		GakuStatus status = GAKU_OK;
		const std::string markersOn = CallPanel(
			"{\"v\":1,\"id\":50,\"type\":\"request\",\"method\":\"lighting.markers\",\"params\":{\"enabled\":true}}",
			status);
		Json markersJson;
		Check(ParseJson(markersOn, markersJson) && markersJson.Get("ok") && markersJson.Get("ok")->AsBool(false), "markers on ok");
		Check(g_markersEnabled.load(), "markers flag on");

		const std::string actorOn = CallPanel(
			"{\"v\":1,\"id\":51,\"type\":\"request\",\"method\":\"lighting.actor\",\"params\":{\"enabled\":true,\"additive\":2.5}}",
			status);
		Json actorJson;
		Check(ParseJson(actorOn, actorJson), "actor on response (disabled by design)");

		const std::string state = CallPanel(
			"{\"v\":1,\"id\":52,\"type\":\"request\",\"method\":\"lighting.state\",\"params\":{}}",
			status);
		Json stateJson;
		Check(ParseJson(state, stateJson), "state json with markers/actor");
		const Json* result = stateJson.Get("result");
		Check(result && result->Get("markers") && result->Get("markers")->AsBool(false), "state markers true");
		const Json* actor = result ? result->Get("actorLighting") : nullptr;
		Check(actor && actor->Get("additive") && actor->Get("status"), "state actor block");

		const std::string actorOff = CallPanel(
			"{\"v\":1,\"id\":53,\"type\":\"request\",\"method\":\"lighting.actor\",\"params\":{\"enabled\":false}}",
			status);
		Json actorOffJson;
		Check(ParseJson(actorOff, actorOffJson), "actor off response (disabled by design)");
		g_markersEnabled.store(false);
	}

	void TestActorMulti()
	{
		const auto resetState = []() {
			{
				std::lock_guard<std::mutex> lock(g_mutex);
				for (ActorTrack& track : g_actors) ReleaseActorRigLocked(track);
			}
			g_actors.clear();
			ClearActorSeen();
			g_actorIdSerial = 0;
			g_actorMultiEnabled.store(false);
			g_actorMultiResetRequest.store(false);
			g_actorMultiReacquire.store(false);
			g_actorCount.store(0);
			g_actorRiggedCount.store(0);
			g_lastSceneChangeTick.store(0);
			g_actorPointer.store(nullptr);
			g_createQueue.clear();
			{
				std::lock_guard<std::mutex> lock(g_actorMultiMutex);
				g_actorMultiStatus = "未启用";
				g_actorIdSnapshot.clear();
			}
		};
		const auto statusText = []() {
			std::lock_guard<std::mutex> lock(g_actorMultiMutex);
			return g_actorMultiStatus;
		};
		resetState();
		Check(g_actorCount.load() == 0 && g_actors.empty(), "actor multi starts empty");
		Vec3 unusedCenter;
		Check(!ReadActorCenterOnce(unusedCenter), "single actor path without pointer stays false");

		void* actorA = reinterpret_cast<void*>(static_cast<uintptr_t>(0x100000000ull) + 0x40);
		void* actorB = reinterpret_cast<void*>(static_cast<uintptr_t>(0x100000000ull) + 0x80);
		// 回调只登记（不调 IL2CPP），同一角色每帧一次 -> 去重。
		ActorPoseCallback(nullptr, actorA);
		ActorPoseCallback(nullptr, actorA);
		Check(g_actorSeenCount.load() == 1, "actor multi dedupes repeated callback");
		ActorPoseCallback(nullptr, actorB);
		Check(g_actorSeenCount.load() == 2, "actor multi tracks distinct actors");
		MaintainActorMulti();
		Check(g_actorCount.load() == 2, "actor multi publishes actor count");
		Check(g_actors.size() == 2, "actor multi keeps a list");
		Check(g_actors.size() == 2 && g_actors[0].id == 1 && g_actors[1].id == 2,
			"actor multi assigns stable ids");
		Check(statusText().find("待命") != std::string::npos, "actor multi status when disabled");

		// 状态字段：即使多人补光未开启，面板也能看到识别到几个角色。
		GakuStatus status = GAKU_OK;
		const std::string stateOff = CallPanel(
			"{\"v\":1,\"id\":70,\"type\":\"request\",\"method\":\"lighting.state\",\"params\":{}}", status);
		Json stateOffJson;
		Check(ParseJson(stateOff, stateOffJson), "actor multi state json");
		const Json* offActor = stateOffJson.Get("result") ? stateOffJson.Get("result")->Get("actorLighting") : nullptr;
		Check(offActor && offActor->Get("actorCount") &&
			static_cast<int>(offActor->Get("actorCount")->Num()) == 2, "state shows actor count while disabled");
		Check(offActor && offActor->Get("actorIds") && offActor->Get("actorIds")->kind == Json::Array &&
			offActor->Get("actorIds")->array.size() == 2, "state shows actor ids while disabled");
		Check(offActor && offActor->Get("multi") && !offActor->Get("multi")->AsBool(true), "state multi off by default");

		// 上限：最多跟踪 kMaxTrackedActors 个角色。
		for (int index = 0; index < kMaxTrackedActors + 3; ++index)
		{
			void* extra = reinterpret_cast<void*>(static_cast<uintptr_t>(0x200000000ull) +
				static_cast<uintptr_t>(index) * 0x40);
			ActorPoseCallback(nullptr, extra);
		}
		Check(g_actorSeenCount.load() == kMaxTrackedActors, "actor multi caps tracked actors");

		// 超时：不需要 Unity 调用即可清掉未再出现的角色。
		for (int index = 0; index < kMaxTrackedActors; ++index)
			g_actorSeenTick[index].store(GetTickCount64() - kActorSeenTtlMs - 100);
		MaintainActorMulti();
		Check(g_actorCount.load() == 0 && g_actors.empty(), "actor multi expires stale actors");

		// 场景切换：挂起期间不碰对象，直接清空角色表。
		ActorPoseCallback(nullptr, actorA);
		MaintainActorMulti();
		Check(g_actors.size() == 1, "actor multi re-enters after expiry");
		{
			g_lastSceneChangeTick.store(GetTickCount64());
			MaintainActorMulti();
			Check(g_actors.empty() && g_actorCount.load() == 0, "actor multi drops actors on scene change");
			Check(statusText().find("场景") != std::string::npos, "actor multi reports scene suspend");
			g_lastSceneChangeTick.store(0);
		}
		// 挂起结束后的第一次维护丢弃挂起期间遗留的指针，下一帧重新登记。
		ActorPoseCallback(nullptr, actorB);
		g_actorMultiReacquire.store(true);
		MaintainActorMulti();
		Check(g_actors.empty() && g_actorCount.load() == 0, "actor multi reacquires after scene suspend");
		ActorPoseCallback(nullptr, actorB);
		MaintainActorMulti();
		Check(g_actorCount.load() == 1, "actor multi repopulates after reacquire");

		// 面板开关：开启只置原子，主线程维护。
		resetState();
		ActorPoseCallback(nullptr, actorA);
		ActorPoseCallback(nullptr, actorB);
		MaintainActorMulti();
		const std::string on = CallPanel(
			"{\"v\":1,\"id\":71,\"type\":\"request\",\"method\":\"lighting.actorMulti\",\"params\":{\"enabled\":true}}", status);
		Json onJson;
		Check(ParseJson(on, onJson) && onJson.Get("ok") && onJson.Get("ok")->AsBool(false), "actor multi on ok");
		Check(g_actorMultiEnabled.load(), "actor multi flag on");
		MaintainActorMulti(); // 离线环境没有 Unity API：只发布状态，不得崩溃
		Check(g_actorCount.load() == 2, "actor multi count survives without runtime");
		const std::string stateOn = CallPanel(
			"{\"v\":1,\"id\":72,\"type\":\"request\",\"method\":\"lighting.state\",\"params\":{}}", status);
		Json stateOnJson;
		Check(ParseJson(stateOn, stateOnJson), "actor multi state json while on");
		const Json* onActor = stateOnJson.Get("result") ? stateOnJson.Get("result")->Get("actorLighting") : nullptr;
		Check(onActor && onActor->Get("multi") && onActor->Get("multi")->AsBool(false), "state actor multi true");
		Check(onActor && onActor->Get("riggedActors") &&
			static_cast<int>(onActor->Get("riggedActors")->Num()) == 0, "state rigged actors zero offline");
		Check(onActor && onActor->Get("multiStatus") && onActor->Get("multiStatus")->Str().size() > 0,
			"state multi status non-empty");

		const std::string off = CallPanel(
			"{\"v\":1,\"id\":73,\"type\":\"request\",\"method\":\"lighting.actorMulti\",\"params\":{\"enabled\":false}}", status);
		Json offJson;
		Check(ParseJson(off, offJson) && offJson.Get("ok") && offJson.Get("ok")->AsBool(false), "actor multi off ok");
		Check(!g_actorMultiEnabled.load(), "actor multi flag off");
		MaintainActorMulti();
		Check(!g_actorMultiResetRequest.load(), "actor multi reset request consumed");
		Check(statusText().find("已关闭") != std::string::npos, "actor multi reports rollback");

		// 灯名 / 预算：纯函数，覆盖多人灯组的命名与上限调度。
		std::string keyName, rimName, invalidName;
		Check(BuildActorRigLightName(1, 0, keyName) && keyName == "GakuLTM Actor 01 Key",
			"actor rig key light name");
		Check(BuildActorRigLightName(1, 1, rimName) && rimName == "GakuLTM Actor 01 Rim",
			"actor rig rim light name");
		Check(keyName != rimName, "actor rig names unique per role");
		Check(!BuildActorRigLightName(0, 0, invalidName), "actor rig rejects invalid actor id");
		Check(!BuildActorRigLightName(1, kActorRigLightsPerActor, invalidName), "actor rig rejects invalid role");
		Check(ActorRigLightBudget(24, 8, 8) == 8, "actor rig budget fits");
		Check(ActorRigLightBudget(24, 20, 8) == 4, "actor rig budget trims to soft limit");
		Check(ActorRigLightBudget(24, 24, 8) == 0, "actor rig budget zero when full");
		Check(ActorRigLightBudget(24, 8, 0) == 0, "actor rig budget zero request");
		Check(ActorRigLightBudget(32, 30, 8) == 2, "actor rig budget respects hard cap");
		{
			ActorTrack sample;
			sample.id = 3;
			sample.boundsCenter = Vec3{ 1.0f, 1.2f, -2.0f };
			sample.yaw = 90.0f;
			Vec3 keyPosition, keyTarget, rimPosition, rimTarget;
			ComputeActorRigPose(sample, 0, keyPosition, keyTarget);
			ComputeActorRigPose(sample, 1, rimPosition, rimTarget);
			Check(Near(keyTarget, Vec3{ sample.boundsCenter.x, sample.boundsCenter.y + 0.15f, sample.boundsCenter.z }),
				"actor rig key aims at the actor");
			Check(Near(rimTarget, Vec3{ sample.boundsCenter.x, sample.boundsCenter.y + 0.15f, sample.boundsCenter.z }),
				"actor rig rim aims at the actor");
			Check(keyPosition.x > sample.boundsCenter.x, "actor rig key stands in front of facing");
			Check(rimPosition.x < sample.boundsCenter.x, "actor rig rim stands behind facing");
			Check(keyPosition.y > sample.boundsCenter.y && rimPosition.y > sample.boundsCenter.y,
				"actor rig lights sit above the actor");
			Check((keyPosition.x != rimPosition.x) || (keyPosition.z != rimPosition.z),
				"actor rig key and rim use different positions");
			const Quat rotation = LookRotationTowards(keyPosition, keyTarget);
			Check(fabsf(sqrtf(rotation.x * rotation.x + rotation.y * rotation.y +
				rotation.z * rotation.z + rotation.w * rotation.w) - 1.0f) < 1e-3f,
				"actor rig look rotation is normalized");
			const CreateRequest request = MakeActorRigRequest(sample, 0);
			Check(request.name == keyName || request.name.find("GakuLTM Actor") == 0,
				"actor rig create request is named");
			Check(request.color.r > 0.0f && request.color.g > 0.0f && request.color.b > 0.0f,
				"actor rig create request has color");
			Check(request.intensity > 0.0f && request.range > 0.0f && request.angle > 1.0f,
				"actor rig create request is a usable light");
		}

		// Reset：关闭并清空角色表，不影响单人路径。
		{
			g_actorMultiEnabled.store(true);
			ActorPoseCallback(nullptr, actorA);
			MaintainActorMulti();
			std::lock_guard<std::mutex> lock(g_mutex);
			RestoreAllLocked();
		}
		Check(!g_actorMultiEnabled.load(), "reset disables actor multi");
		Check(g_actors.empty() && g_actorCount.load() == 0, "reset clears actor list");

		// 未启用时仍然统计角色（面板可见），且不建灯。
		ActorPoseCallback(nullptr, actorB);
		MaintainActorMulti();
		Check(g_actorCount.load() == 1, "actor count visible after reset");
		Check(g_createQueue.empty(), "actor multi does not queue lights while disabled");
		resetState();
	}

	void TestKeyboardProtocol()
	{
		GakuStatus status = GAKU_OK;
		const std::string keyboard = CallPanel(
			"{\"v\":1,\"id\":60,\"type\":\"request\",\"method\":\"lighting.keyboard\",\"params\":{\"enabled\":true}}",
			status);
		Json keyboardJson;
		Check(ParseJson(keyboard, keyboardJson) && keyboardJson.Get("ok") && keyboardJson.Get("ok")->AsBool(false), "keyboard on ok");
		Check(g_keyboardEnabled.load(), "keyboard flag on");

		const std::string select = CallPanel(
			"{\"v\":1,\"id\":61,\"type\":\"request\",\"method\":\"lighting.select\",\"params\":{\"id\":42}}",
			status);
		Json selectJson;
		Check(ParseJson(select, selectJson) && selectJson.Get("ok") && selectJson.Get("ok")->AsBool(false), "select ok");
		Check(g_selectedTrackId.load() == 42, "selected track id");

		const std::string state = CallPanel(
			"{\"v\":1,\"id\":62,\"type\":\"request\",\"method\":\"lighting.state\",\"params\":{}}",
			status);
		Json stateJson;
		Check(ParseJson(state, stateJson), "state json keyboard");
		const Json* result = stateJson.Get("result");
		Check(result && result->Get("keyboard") && result->Get("keyboard")->AsBool(false), "state keyboard true");
		Check(result && result->Get("selectedId") && static_cast<int>(result->Get("selectedId")->Num()) == 42, "state selected id");

		g_keyboardEnabled.store(false);
		g_selectedTrackId.store(0);
	}

	void TestSosPreset()
	{
		std::ifstream file("presets/SOS_live.json");
		Check(file.good(), "sos live preset exists");
		if (!file.good()) return;
		std::stringstream buffer;
		buffer << file.rdbuf();
		const std::string text = buffer.str();
		Json root;
		Check(ParseJson(text, root), "sos preset json");
		std::vector<Track> tracks;
		bool follow = false;
		Check(TracksFromJson(root, tracks, follow), "sos preset tracks parse");
		Check(follow, "sos preset follow true");
		Check(tracks.size() == 8, "sos preset track count");
		size_t keys = 0;
		bool anyPosition = false;
		bool anyRotation = false;
		for (const Track& track : tracks)
		{
			keys += track.keys.size();
			for (const Key& key : track.keys)
			{
				anyPosition = anyPosition || key.hasPosition;
				anyRotation = anyRotation || key.hasRotation;
			}
		}
		Check(keys > 120, "sos preset key count");
		Check(!anyPosition, "sos preset keys do not move positions");
		Check(anyRotation, "sos preset has sweep rotation keys");
		Check(tracks[0].name == "SOS Key L", "sos preset first track");
		Check(root.Get("rigDistance") != nullptr, "sos preset rig distance");
		{
			std::ifstream stageFile("presets/SOS_stage.json");
			Check(stageFile.good(), "sos stage preset exists");
			if (stageFile.good())
			{
				std::stringstream stageBuffer;
				stageBuffer << stageFile.rdbuf();
				Json stageRoot;
				Check(ParseJson(stageBuffer.str(), stageRoot), "sos stage json");
				const Json* stageRig = stageRoot.Get("rig");
				Check(stageRig && stageRig->kind == Json::Array && stageRig->array.size() == 10, "sos stage rig count");
				std::vector<Track> stageTracks;
				bool stageFollow = false;
				Check(TracksFromJson(stageRoot, stageTracks, stageFollow), "sos stage tracks parse");
				Check(stageTracks.size() == 10, "sos stage track count");
			}
		}
		std::ifstream studioFile("presets/SOS_studio.json");
		Check(studioFile.good(), "sos studio preset exists");
		const Json* rig = root.Get("rig");
		Check(rig && rig->kind == Json::Array && rig->array.size() == 8, "sos preset rig count");
		if (rig && rig->array.size() == 8)
		{
			const Json& first = rig->array[0];
			Check(first.Get("name") && first.Get("name")->Str() == "SOS Key L", "sos rig name");
			Check(first.Get("offset") && first.Get("offset")->array.size() == 3, "sos rig offset");
		}
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_tracks = tracks;
			const std::string encoded = TracksToJsonLocked();
			Check(encoded.find("\"pos\"") == std::string::npos, "sos preset does not serialize position");
			g_tracks.clear();
		}
	}

	void TestAutoTools()
	{
		uint32_t required = 0;
		Check(ToolState(nullptr, "{}", 0, nullptr, &required) == GAKU_E_SIZE, "autotools state asks size");
		Check(required > 16, "autotools state required size");
		std::vector<char> buffer(required, 0);
		Check(ToolState(nullptr, "{}", required, buffer.data(), &required) == GAKU_OK, "autotools state ok");
		const std::string state(buffer.data());
		Json stateJson;
		Check(ParseJson(state, stateJson), "autotools state json");
		Check(state.find("\"plugin\":\"gakultm\"") != std::string::npos, "autotools state plugin");
		Check(state.find("\"motion\"") != std::string::npos, "autotools state motion block");

		required = 0;
		Check(ToolFlash(nullptr, "{\"seconds\":1,\"intensity\":8}", 0, nullptr, &required) == GAKU_E_SIZE, "autotools flash size");
		buffer.assign(required, 0);
		Check(ToolFlash(nullptr, "{\"seconds\":1,\"intensity\":8}", required, buffer.data(), &required) == GAKU_OK, "autotools flash ok");
		Check(g_flashUntil.load() > GetTickCount64(), "autotools flash deadline set");
		Check(Near(g_flashIntensity.load(), 8.0f), "autotools flash intensity");

		required = 0;
		Check(ToolGain(nullptr, "{\"value\":25}", 0, nullptr, &required) == GAKU_E_SIZE, "autotools gain size");
		buffer.assign(required, 0);
		Check(ToolGain(nullptr, "{\"value\":25}", required, buffer.data(), &required) == GAKU_OK, "autotools gain ok");
		Check(Near(g_gain.load(), 25.0f), "autotools gain applied");
		g_gain.store(10.0f);

		g_scanRequested.store(false);
		required = 0;
		Check(ToolScan(nullptr, "{}", 0, nullptr, &required) == GAKU_E_SIZE, "autotools scan size");
		buffer.assign(required, 0);
		Check(ToolScan(nullptr, "{}", required, buffer.data(), &required) == GAKU_OK, "autotools scan ok");
		Check(g_scanRequested.load(), "autotools scan flags request");

		required = 0;
		Check(ToolPresetLoad(nullptr, "{}", 0, nullptr, &required) == GAKU_E_SIZE, "autotools preset size");
		buffer.assign(required, 0);
		Check(ToolPresetLoad(nullptr, "{}", required, buffer.data(), &required) == GAKU_OK, "autotools preset response");
		Check(std::string(buffer.data()).find("name required") != std::string::npos, "autotools preset requires name");
	}

	void TestMotionResponse()
	{
		const std::string response =
			"{\"v\":1,\"type\":\"response\",\"id\":3,\"ok\":true,\"result\":{\"player\":"
			"{\"state\":\"paused\",\"time\":12.25,\"duration\":185.5,\"speed\":0.5}}}";
		const size_t position = response.find("\"player\"");
		Check(position != std::string::npos, "motion player found");
		const size_t brace = response.find('{', position);
		Json player;
		JsonParser parser(response.c_str() + brace);
		Check(parser.Parse(player), "motion player parse");
		Check(player.Get("state") && player.Get("state")->Str() == "paused", "motion state");
		Check(player.Get("time") && Near(static_cast<float>(player.Get("time")->Num()), 12.25f, 1e-3f), "motion time");
		Check(player.Get("duration") && Near(static_cast<float>(player.Get("duration")->Num()), 185.5f, 1e-3f), "motion duration");
		Check(player.Get("speed") && Near(static_cast<float>(player.Get("speed")->Num()), 0.5f, 1e-3f), "motion speed");
	}
}

int main()
{
	TestJson();
	TestQuaternion();
	TestSampling();
	TestTracksJsonRoundTrip();
	TestNames();
	TestMotionResponse();
	TestPanelProtocol();
	TestPresets();
	TestCreateProtocol();
	TestCameraProtocol();
	TestMarkersActorProtocol();
	TestActorMulti();
	TestKeyboardProtocol();
	TestSosPreset();
	TestAutoTools();
	printf("%s  %d/%d checks passed\n", g_failures == 0 ? "PASS" : "FAIL", g_checks - g_failures, g_checks);
	return g_failures == 0 ? 0 : 1;
}
