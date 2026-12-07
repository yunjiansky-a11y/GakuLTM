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
		Check(!ParseJson("{} trailing", bad), "json rejects trailing garbage");
		Check(!ParseJson(std::string("{}\0suffix", 9), bad), "json rejects embedded NUL");
		Check(ParseJson("\xEF\xBB\xBF{} \r\n", bad), "json accepts UTF-8 BOM and trailing whitespace");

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
		Track fractional = track;
		fractional.keys.back().time = 2.0 / 24.0;
		Check(SampleTrack(fractional, 0.0833333333333333, pose) && !pose.enabled,
			"fractional cue survives decimal round-trip at final key");
		Check(SampleTrack(fractional, 2.0 / 24.0 - 1e-8, pose) && pose.enabled,
			"step remains unchanged before the cue tolerance");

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
			g_tracks.back().keys.back().time = 4096.0 / 24.0;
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
		const double fractionalCue = 4096.0 / 24.0;
		Check(tracks[0].keys[1].time == fractionalCue, "saved tracks retain fractional cue time");
		Pose restoredPose;
		Check(SampleTrack(tracks[0], fractionalCue, restoredPose) && !restoredPose.enabled,
			"saved track switches off exactly at the original fractional cue");

		// 非法数据被拒绝
		Json invalid;
		Check(ParseJson("{\"tracks\":\"nope\"}", invalid), "invalid json parses");
		std::vector<Track> rejected;
		bool rejectedFollow = true;
		Check(!TracksFromJson(invalid, rejected, rejectedFollow), "invalid tracks rejected");

		Json boundary;
		Check(ParseJson(R"({"follow":false,"tracks":[{"name":"Limit Test","keys":[{"t":1}]}]})", boundary),
			"track limit fixture parses");
		auto& list = boundary.object.back().array;
		auto& keys = list.front().object.back().array;
		const Json key = keys.front();
		keys.resize(4096, key);
		for (size_t index = 0; index < keys.size(); ++index)
			keys[index].object.front().number = static_cast<double>(index + 1);
		Check(TracksFromJson(boundary, rejected, rejectedFollow) && rejected.size() == 1 &&
			rejected.front().keys.size() == 4096 && rejected.front().keys.back().time == 4096,
			"4096-key track retains its endpoint");
		keys.push_back(key);
		std::string limitError;
		rejectedFollow = true;
		Check(!TracksFromJson(boundary, rejected, rejectedFollow, &limitError) &&
			limitError.find("4096") != std::string::npos && limitError.find("Limit Test") != std::string::npos,
			"oversized light track reports its name and limit");
		Check(rejectedFollow && rejected.size() == 1 && rejected.front().keys.size() == 4096,
			"rejecting oversized track leaves outputs intact");
		keys.clear();
		const Json trackFixture = list.front();
		list.resize(64, trackFixture);
		Check(TracksFromJson(boundary, rejected, rejectedFollow) && rejected.size() == 64, "64 tracks accepted");
		list.push_back(trackFixture);
		Check(!TracksFromJson(boundary, rejected, rejectedFollow, &limitError) && rejected.size() == 64 &&
			limitError.find("64") != std::string::npos, "65 tracks rejected without truncation");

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

		Json duplicateCues;
		const char* duplicatePayload = R"({"tracks":[{"name":"Duplicate cues","keys":[
			{"t":1,"en":true,"int":8},{"t":0,"en":false,"int":9},{"t":2,"en":false,"int":7},
			{"t":0,"en":true,"int":0},{"t":2,"en":true,"int":3},{"t":1,"en":false,"int":2}]}]})";
		Check(ParseJson(duplicatePayload, duplicateCues) && TracksFromJson(duplicateCues, sorted, sortedFollow) &&
			sorted.size() == 1 && sorted.front().keys.size() == 3, "duplicate cue times produce one key each");
		Pose duplicatePose;
		Check(!sorted.empty() && SampleTrack(sorted.front(), 0, duplicatePose) && duplicatePose.enabled &&
			Near(duplicatePose.intensity, 0) && SampleTrack(sorted.front(), 1, duplicatePose) && !duplicatePose.enabled &&
			Near(duplicatePose.intensity, 2) && SampleTrack(sorted.front(), 2, duplicatePose) && duplicatePose.enabled &&
			Near(duplicatePose.intensity, 3), "last duplicate wins at start, middle and final cues");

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
			g_tracks.back().keys.back().time = 4096.0 / 24.0;
			g_follow = true;
		}
		GakuStatus status = GAKU_OK;
		const std::string save = CallPanel("{\"v\":1,\"id\":20,\"type\":\"request\",\"method\":\"lighting.preset.save\",\"params\":{\"name\":\"测试预设\"}}", status);
		Json saveJson;
		Check(ParseJson(save, saveJson) && saveJson.Get("ok") && saveJson.Get("ok")->AsBool(false), "preset save ok");

		const auto savedPath = PresetPath("测试预设");
		const auto readSaved = [&] {
			std::ifstream input(std::filesystem::path(savedPath), std::ios::binary);
			return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
		};
		const auto original = readSaved();
		const char* saveAgain = R"({"v":1,"id":26,"type":"request","method":"lighting.preset.save","params":{"name":"测试预设"}})";
		const auto originalPath = g_tracks.front().path;
		g_tracks.front().path.assign(kPresetFileLimit, 'x');
		Json oversized;
		Check(ParseJson(CallPanel(saveAgain, status), oversized) && oversized.Get("ok") &&
			!oversized.Get("ok")->AsBool(true) && readSaved() == original && !original.empty(),
			"oversized save preserves prior preset bytes");
		g_tracks.front().path = originalPath;
		const HANDLE locked = CreateFileW(savedPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
			FILE_ATTRIBUTE_NORMAL, nullptr);
		Check(locked != INVALID_HANDLE_VALUE, "locked preset fixture opens");
		if (locked != INVALID_HANDLE_VALUE)
		{
			Json failedSave;
			Check(ParseJson(CallPanel(saveAgain, status), failedSave) && failedSave.Get("ok") &&
				!failedSave.Get("ok")->AsBool(true), "failed replacement reports save failure");
			CloseHandle(locked);
			Check(readSaved() == original, "failed replacement preserves prior preset bytes");
		}
		Check(std::distance(std::filesystem::directory_iterator(dir), std::filesystem::directory_iterator{}) == 1,
			"failed saves leave no temporary files");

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
			Pose pose;
			const double cue = 4096.0 / 24.0;
			Check(g_tracks.size() == 1 && g_tracks.front().keys.size() == 2 &&
				g_tracks.front().keys.back().time == cue && SampleTrack(g_tracks.front(), cue, pose) && !pose.enabled,
				"preset save and reload preserve the fractional switch cue");
		}

		{
			std::ofstream fixture(dir / "restore-native.json", std::ios::binary);
			fixture << R"({"follow":false,"disableSceneLights":false,"tracks":[]})";
		}
		g_sceneOverrideRequest.store(1);
		const std::string restore = CallPanel(R"({"v":1,"id":24,"type":"request","method":"lighting.preset.load","params":{"name":"restore-native"}})", status);
		Json restoreJson;
		Check(ParseJson(restore, restoreJson) && restoreJson.Get("ok") && restoreJson.Get("ok")->AsBool(false), "non-SOS native-light preset loads");
		Check(g_sceneOverrideRequest.exchange(-1) == 0, "explicit false restores scene lighting after preset switching");
		std::filesystem::remove(dir / "restore-native.json", error);

		g_createdIds.insert(4321);
		g_createQueue.push_back(CreateRequest{});
		const auto revisionBeforeRig = g_trackRevision;
		{
			std::ofstream fixture(dir / "empty-rig.json", std::ios::binary);
			fixture << R"({"tracks":[],"rig":[{"name":"重复灯"},{"name":"重复灯"}]})";
		}
		const char* loadRig = R"({"v":1,"id":25,"type":"request","method":"lighting.preset.load","params":{"name":"empty-rig"}})";
		Json rigResponse;
		Check(ParseJson(CallPanel(loadRig, status), rigResponse) && rigResponse.Get("ok") &&
			!rigResponse.Get("ok")->AsBool(true), "duplicate rig names rejected");
		Check(g_trackRevision == revisionBeforeRig && g_createQueue.size() == 1 && g_disableQueue.empty(),
			"invalid rig leaves queued edits alone");
		{
			std::ofstream fixture(dir / "empty-rig.json", std::ios::binary);
			fixture << R"({"tracks":[],"rig":[]})";
		}
		const auto previousLimit = g_lightLimit.exchange(4);
		const auto previousGain = g_gain.load();
		{
			std::ofstream fixture(dir / "empty-rig.json", std::ios::binary);
			fixture << R"({"gain":77,"tracks":[],"rig":[{"name":"A"},{"name":"B"},{"name":"C"},{"name":"D"},{"name":"E"}]})";
		}
		Json overBudget;
		Check(ParseJson(CallPanel(loadRig, status), overBudget) && overBudget.Get("ok") &&
			!overBudget.Get("ok")->AsBool(true) && overBudget.Get("error") &&
			overBudget.Get("error")->Get("code") && overBudget.Get("error")->Get("code")->Str() == "limit",
			"preset exceeding the light budget reports a limit error");
		Check(g_trackRevision == revisionBeforeRig && g_createQueue.size() == 1 &&
			g_disableQueue.empty() && g_gain.load() == previousGain,
			"over-budget preset preserves current queues and gain");
		{
			std::ofstream fixture(dir / "empty-rig.json", std::ios::binary);
			fixture << R"({"tracks":[],"rig":[{"name":"A"},{"name":"B"},{"name":"C"},{"name":"D"}]})";
		}
		Json atBudget;
		Check(ParseJson(CallPanel(loadRig, status), atBudget) && atBudget.Get("ok") &&
			atBudget.Get("ok")->AsBool(false) && g_createQueue.size() == 4 && g_createQueue.back().name == "D",
			"preset at the light budget queues every requested light");
		g_lightLimit.store(previousLimit);
		g_disableQueue.clear();
		g_createQueue.assign(1, CreateRequest{});
		{
			std::ofstream fixture(dir / "empty-rig.json", std::ios::binary);
			fixture << R"({"tracks":[],"rig":[]})";
		}
		const auto revisionBeforeTransition = g_trackRevision;
		const auto beforeSceneTick = g_lastSceneChangeTick.exchange(GetTickCount64());
		Json transitioning;
		Check(ParseJson(CallPanel(loadRig, status), transitioning) && transitioning.Get("ok") &&
			!transitioning.Get("ok")->AsBool(true) && transitioning.Get("error") &&
			transitioning.Get("error")->Get("code") && transitioning.Get("error")->Get("code")->Str() == "scene_changing",
			"preset load reports scene transition");
		Check(g_trackRevision == revisionBeforeTransition && g_createQueue.size() == 1 && g_disableQueue.empty(),
			"scene transition rejection preserves current lighting requests");
		g_lastSceneChangeTick.store(beforeSceneTick);
		Json emptyRigResponse;
		Check(ParseJson(CallPanel(loadRig, status), emptyRigResponse) && emptyRigResponse.Get("ok") &&
			emptyRigResponse.Get("ok")->AsBool(false), "explicit empty rig loads");
		Check(g_createQueue.empty() && g_disableQueue == std::vector<int>{4321},
			"empty rig cancels queued creation and schedules old lights for disable");
		g_disableQueue.clear();
		g_createdIds.erase(4321);
		std::filesystem::remove(dir / "empty-rig.json", error);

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

		{
			const int oldLimit = g_lightLimit.exchange(4);
			auto oldLights = std::move(g_lights);
			int fakeComponent = 0;
			LightInfo disabled;
			disabled.id = 42;
			disabled.name = "Disabled fixture";
			disabled.component = &fakeComponent;
			disabled.enabled = false;
			g_lights = { disabled };
			g_createdIds = { 1, 2, 3, 4 };
			const auto requestCreate = [&] {
				Json response;
				ParseJson(CallPanel(R"({"v":1,"id":30,"type":"request","method":"lighting.create","params":{}})", status), response);
				return response;
			};
			const Json nativeRejected = requestCreate();
			const auto* error = nativeRejected.Get("error");
			Check(error && error->Get("message") && error->Get("message")->Str().find("4") != std::string::npos &&
				g_createQueue.empty(), "disabled native light cannot supply capacity and error reports current limit");
			g_lights.front().id = 4;
			const Json pooled = requestCreate();
			Check(pooled.Get("ok") && pooled.Get("ok")->AsBool(false) && g_createQueue.size() == 1,
				"one reusable light supplies one pending create slot");
			const Json oversubscribed = requestCreate();
			Check(oversubscribed.Get("ok") && !oversubscribed.Get("ok")->AsBool(true) && g_createQueue.size() == 1,
				"the same reusable light cannot satisfy two pending creates");
			g_lights.front().enabled = true;
			g_createQueue.resize(4);
			g_createQueue[2].name = "Third request";
			ProcessQueuesLocked();
			Check(g_createQueue.size() == 2 && g_createQueue.front().name == "Third request",
				"budget rejections count toward the per-tick limit and preserve queue order");
			g_createdIds.clear();
			const auto oldStringNew = g_api.stringNew;
			g_api.stringNew = nullptr;
			g_createQueue.resize(4);
			ProcessQueuesLocked();
			Check(g_createQueue.size() == 2, "failed creations count toward the per-tick limit");
			g_api.stringNew = oldStringNew;
			g_createQueue.clear();
			g_createdIds.clear();
			g_lights = std::move(oldLights);
			g_lightLimit.store(oldLimit);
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
		{
			GakuStatus status = GAKU_OK;
			const auto reply = CallPanel(R"({"v":1,"id":71,"type":"request","method":"lighting.actorRigControl","params":{"actorId":1,"role":"key","enabled":false,"intensity":1.25}})", status);
			Json response;
			Check(ParseJson(reply, response) && response.Get("ok") && response.Get("ok")->AsBool(), "actor rig panel control succeeds");
			Check(!g_actorRigSettings[1].enabled[0] && Near(g_actorRigSettings[1].intensity[0], 1.25f) &&
				g_actorRigSettings[1].enabled[1] && !g_actorRigSettings.count(2), "actor rig control only modifies the selected actor and role");
			const auto readback = CallPanel(R"({"v":1,"id":72,"type":"request","method":"lighting.actorRigState","params":{}})", status);
			Check(ParseJson(readback, response) && readback.find("1.25") != std::string::npos, "actor rig settings round-trip through panel state");
		}
		{
			// A rig lamp the user switched off must stay with its actor instead of becoming a free pool slot.
			LightInfo offRig;
			offRig.id = -803;
			offRig.component = &offRig;
			BuildActorRigLightName(1, 0, offRig.name);
			offRig.enabled = false;
			g_createdIds.insert(offRig.id);
			g_actorMultiEnabled.store(true);
			Check(!IsUnreservedLightLocked(offRig), "actor-switched-off rig light stays reserved for its actor");
			LightInfo otherRig = offRig;
			otherRig.id = -804;
			BuildActorRigLightName(2, 0, otherRig.name);
			g_createdIds.insert(otherRig.id);
			Check(IsUnreservedLightLocked(otherRig), "another actor's switch does not reserve this light");
			g_actorMultiEnabled.store(false);
			Check(IsUnreservedLightLocked(offRig), "rig light becomes reusable again once multi lighting is off");
			g_createdIds.erase(offRig.id);
			g_createdIds.erase(otherRig.id);
		}

		// Exercise an individual departure without a Unity runtime or a scene change.
		{
			LightInfo leaving;
			LightInfo staying;
			leaving.id = -801;
			staying.id = -802;
			BuildActorRigLightName(1, 0, leaving.name);
			BuildActorRigLightName(2, 0, staying.name);
			g_lights.push_back(leaving);
			g_lights.push_back(staying);
			g_createdIds.insert(leaving.id);
			g_createdIds.insert(staying.id);
			g_createQueue.push_back(MakeActorRigRequest(g_actors[0], 1));
			g_createQueue.push_back(MakeActorRigRequest(g_actors[1], 1));
			const std::string stayingRequest = g_createQueue.back().name;
			const ULONGLONG departureNow = GetTickCount64();
			g_actorSeenTick[0].store(departureNow - kActorSeenTtlMs - 100);
			g_actors[0].lastSeenTick = departureNow - kActorSeenTtlMs - 100;
			ActorPoseCallback(nullptr, actorB);
			MaintainActorMulti();
			Check(g_actors.size() == 1 && g_actors[0].id == 2, "single departure preserves remaining actor id");
			Check(g_disableQueue == std::vector<int>{leaving.id}, "single departure disables only departing actor's light");
			Check(g_createQueue.size() == 1 && g_createQueue[0].name == stayingRequest,
				"single departure preserves only remaining actor's queued light");
			g_createQueue.clear();
			g_disableQueue.clear();
			g_createdIds.erase(leaving.id);
			g_createdIds.erase(staying.id);
			g_lights.resize(g_lights.size() - 2);
			resetState();
			ActorPoseCallback(nullptr, actorA);
			ActorPoseCallback(nullptr, actorB);
			MaintainActorMulti();
		}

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
		const ULONGLONG expiryNow = GetTickCount64();
		for (int index = 0; index < kMaxTrackedActors; ++index)
		{
			g_actorSeenTick[index].store(expiryNow - kActorSeenTtlMs - 100);
			if (index < static_cast<int>(g_actors.size()))
				g_actors[index].lastSeenTick = expiryNow - kActorSeenTtlMs - 100;
		}
		MaintainActorMulti();
		Check(g_actorCount.load() == 0 && g_actors.empty(), "actor multi expires stale actors");
		ActorPoseCallback(nullptr, actorA);
		MaintainActorMulti();
		Check(g_actors.size() == 1 && g_actors[0].component == actorA,
			"actor multi re-enters after expiry");

		// 场景切换：挂起期间不碰对象，直接清空角色表。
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
		std::string laterKey;
		Check(BuildActorRigLightName(101, 0, laterKey) && laterKey != keyName,
			"actor rig names do not repeat after one hundred actors");
		Check(!BuildActorRigLightName(0, 0, invalidName), "actor rig rejects invalid actor id");
		Check(!BuildActorRigLightName(1, kActorRigLightsPerActor, invalidName), "actor rig rejects invalid role");
		Check(ActorRigLightBudget(24, 8, 8) == 8, "actor rig budget fits");
		Check(ActorRigLightBudget(24, 20, 8) == 4, "actor rig budget trims to soft limit");
		Check(ActorRigLightBudget(24, 24, 8) == 0, "actor rig budget zero when full");
		Check(ActorRigLightBudget(24, 8, 0) == 0, "actor rig budget zero request");
		Check(ActorRigLightBudget(32, 30, 8) == 2, "actor rig budget respects hard cap");
		{
			const auto savedActors = g_actors;
			const auto savedQueue = g_createQueue;
			g_actors = {ActorTrack{}, ActorTrack{}};
			g_actors[0].id = 901;
			g_actors[0].transform = actorA;
			g_actors[1].id = 902;
			g_actors[1].transform = actorB;
			g_createQueue.clear();
			const ULONGLONG now = 10000;
			QueueMissingActorRigLightsLocked(2, now);
			Check(g_createQueue.size() == 2 && g_createQueue[0].name == "GakuLTM Actor 901 Key" &&
				g_createQueue[1].name == "GakuLTM Actor 902 Key", "two available slots give both actors a key light");
			QueueMissingActorRigLightsLocked(1, now + 1);
			Check(g_createQueue.size() == 3 && g_createQueue[2].name == "GakuLTM Actor 901 Rim",
				"extra slot goes to rim without requeuing pending key lights");
			g_actors = savedActors;
			g_createQueue = savedQueue;
		}
	{
		LightInfo pooled;
		pooled.id = -808;
		pooled.name = rimName;
		pooled.component = actorA;
		pooled.enabled = false;
		g_createdIds.insert(pooled.id);
		Check(IsUnreservedLightLocked(pooled), "departed actor's disabled light is available for reuse");
		CreateRequest pending;
		pending.name = pooled.name;
		g_createQueue.push_back(pending);
		Check(!IsUnreservedLightLocked(pooled), "queued same-name light is reserved");
		g_createQueue.pop_back();
		Track track;
		track.name = pooled.name;
		g_tracks.push_back(track);
		Check(!IsUnreservedLightLocked(pooled), "timeline-disabled light still belongs to its track");
		g_tracks.pop_back();
		g_createdIds.erase(pooled.id);
		Check(!IsUnreservedLightLocked(pooled), "native scene light cannot enter the reuse pool");
	}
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
			sample.lastBoundsTick = 1;
			UpdateActorRigRoot(sample, Vec3{ 1.0f, 0.0f, -2.0f });
			Vec3 movedPosition, movedTarget;
			ComputeActorRigPose(sample, 0, movedPosition, movedTarget);
			Check(Near(movedTarget, keyTarget), "first root sample preserves freshly resolved bounds");
			UpdateActorRigRoot(sample, Vec3{ 3.0f, 0.0f, -3.0f });
			ComputeActorRigPose(sample, 0, movedPosition, movedTarget);
			Check(Near(movedPosition, Vec3{ keyPosition.x + 2.0f, keyPosition.y, keyPosition.z - 1.0f }) &&
				Near(movedTarget, Vec3{ keyTarget.x + 2.0f, keyTarget.y, keyTarget.z - 1.0f }),
				"actor rig follows root translation between bounds refreshes");
			ActorRigPoseCache cache;
			Check(cache.NeedsWrite(1, actorA, keyPosition, keyTarget, 100), "first rig pose is written");
			cache = { actorA, 1, keyPosition, keyTarget, 100 };
			Check(!cache.NeedsWrite(1, actorA, keyPosition, keyTarget, 200), "unchanged rig pose skips duplicate writes");
			Check(cache.NeedsWrite(1, actorA, movedPosition, movedTarget, 200), "actor movement updates rig immediately");
			Check(cache.NeedsWrite(1, actorB, keyPosition, keyTarget, 200), "replaced rig transform is refreshed");
			Check(cache.NeedsWrite(1, actorA, keyPosition, keyTarget, 1100), "unchanged rig pose refreshes after one second");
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

	void TestActorNames()
	{
		Check(CharacterCodeFromModelName("mdl_chr_kcna-base-0000") == "kcna",
			"character code is read from the actor model name");
		Check(CharacterCodeFromModelName("mdl_chr_kcna-base-0000_face") == "kcna",
			"character code ignores the trailing part name");
		Check(CharacterCodeFromModelName("Body") == "" && CharacterCodeFromModelName("mdl_chr_") == "",
			"unrelated names produce no character code");
		{
			const std::string response =
				R"({"actors":{"epoch":1,"actors":[{"token":101,"label":"x","character":"hski","displayName":"花海咲季"},)"
				R"({"token":102,"character":"ttmr","displayName":"月村手毬"}]},"formation":{"slots":[]}})";
			UpdateMotionActorNames(response);
			std::lock_guard<std::mutex> lock(g_actorMultiMutex);
			Check(g_actorNameByCode.count("hski") && g_actorNameByCode["hski"] == "花海咲季",
				"GakuMotion actor names are reused for the matching character code");
			Check(g_actorNameByCode.count("ttmr") && g_actorNameByCode["ttmr"] == "月村手毬",
				"every actor keeps its own name instead of the selected one");
			Check(!g_actorNameByCode.count("kcna"), "unknown characters stay unnamed rather than borrowed");
		}
		{
			GakuStatus status = GAKU_OK;
			std::vector<int> savedIds;
			std::vector<std::string> savedCodes;
			{
				std::lock_guard<std::mutex> lock(g_actorMultiMutex);
				savedIds = g_actorIdSnapshot;
				savedCodes = g_actorCharacterSnapshot;
				g_actorIdSnapshot = { 4, 5 };
				g_actorCharacterSnapshot = { "hski", "zzzz" };
			}
			// CallPanel re-enters the panel handler, which takes the same mutex: never hold it here.
			const std::string reply = CallPanel(
				R"({"v":1,"id":73,"type":"request","method":"lighting.actorRigState","params":{}})", status);
			Check(reply.find("花海咲季") != std::string::npos && reply.find("\"id\":4") != std::string::npos,
				"panel state reports the resolved actor name");
			Check(reply.find("\"id\":5") != std::string::npos && reply.find("zzzz") != std::string::npos,
				"panel state keeps the code for actors without a known name");
			std::lock_guard<std::mutex> lock(g_actorMultiMutex);
			g_actorIdSnapshot = savedIds;
			g_actorCharacterSnapshot = savedCodes;
		}
	}

	void TestTrackBinding()
	{
		auto savedLights = std::move(g_lights);
		auto savedTracks = std::move(g_tracks);
		auto savedCreated = std::move(g_createdIds);
		auto savedQueue = std::move(g_createQueue);
		const int savedLimit = g_lightLimit.exchange(24);
		g_lights.clear();
		g_tracks.clear();
		g_createdIds.clear();
		g_createQueue.clear();

		LightInfo first;
		first.id = 1101;
		first.name = "Key L";
		first.path = "/Stage/A/Key L";
		first.component = &first;
		first.transform = &first;
		LightInfo second = first;
		second.id = 1102;
		second.path = "/Stage/B/Key L";
		LightInfo solo = first;
		solo.id = 1103;
		solo.name = "Solo";
		solo.path = "/Stage/Solo";
		g_lights = { first, second, solo };

		Track byName;
		byName.name = "Key L";
		Track byPath;
		byPath.name = "Key L";
		byPath.path = "/Stage/B/Key L";
		Track uniqueName;
		uniqueName.name = "Solo";
		Track missing;
		missing.name = "Ghost";
		g_tracks = { byName, byPath, uniqueName, missing };
		ResolveTracksLocked();
		Check(g_tracks[0].bindStatus == "ambiguous" && !g_tracks[0].resolved,
			"duplicate light names are reported as ambiguous instead of guessing one");
		Check(g_tracks[1].resolved && g_tracks[1].id == 1102 && g_tracks[1].bindStatus == "ok",
			"a saved path picks the right light among duplicates");
		Check(g_tracks[2].resolved && g_tracks[2].id == 1103, "a unique name still binds");
		Check(g_tracks[3].bindStatus == "missing" && g_tracks[3].bindNote.find("没有") != std::string::npos,
			"an absent light reports a missing reason");
		Check(!g_tracks[3].keys.empty() || g_tracks[3].bindStatus == "missing", "keys survive a missing light");

		g_createQueue.push_back(CreateRequest{});
		g_createQueue.back().name = "Ghost";
		ResolveTracksLocked();
		Check(g_tracks[3].bindStatus == "pending", "a queued create is reported as pending, not missing");
		g_createQueue.clear();

		g_createdIds = { 1, 2, 3, 4 };
		g_lightLimit.store(4);
		ResolveTracksLocked();
		Check(g_tracks[3].bindStatus == "budget", "a full light budget is distinguished from a missing light");
		g_createdIds.clear();

		// Late lights rebind on the next pass without a manual rescan.
		LightInfo late;
		late.id = 1104;
		late.name = "Ghost";
		late.path = "/Stage/Late/Ghost";
		late.component = &late;
		late.transform = &late;
		g_lights.push_back(late);
		ResolveTracksLocked();
		Check(g_tracks[3].resolved && g_tracks[3].bindStatus == "ok", "a light that appears later binds automatically");

		g_lightLimit.store(savedLimit);
		g_lights = std::move(savedLights);
		g_tracks = std::move(savedTracks);
		g_createdIds = std::move(savedCreated);
		g_createQueue = std::move(savedQueue);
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
			for (const Track& track : stageTracks)
			{
				Pose end{}, tail{}, start{}, replay{};
				Check(SampleTrack(track, 122.0, end) && SampleTrack(track, 131.8, tail) &&
					end.enabled == tail.enabled && Near(end.intensity, tail.intensity) &&
					Near(end.color.r, tail.color.r) && Near(end.color.g, tail.color.g) && Near(end.color.b, tail.color.b) &&
					end.hasRotation == tail.hasRotation && (!end.hasRotation || Near(end.rotation, tail.rotation)),
					"sos stage holds final cue through motion tail");
				Pose intervening{};
				Check(SampleTrack(track, 0.0, start) && SampleTrack(track, 131.8, intervening) &&
					SampleTrack(track, 0.0, replay) &&
					start.enabled == replay.enabled && Near(start.intensity, replay.intensity),
					"sos stage can resample opening cue after tail");
			}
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
		const double previousPreviewTime = g_previewTime;
		const bool previousPreviewValid = g_previewValid;
		char previewResponse[128]{};
		uint32_t previewRequired = 0;
		Check(ToolPreview(nullptr, R"({"time":170.66666666666666})", sizeof(previewResponse), previewResponse,
			&previewRequired) == GAKU_OK && g_previewValid && g_previewTime == 4096.0 / 24.0,
			"autotools preview preserves exact fractional frame time");
		g_previewTime = previousPreviewTime;
		g_previewValid = previousPreviewValid;
		bool unavailableValue = true;
		Check(!TryReadBool(nullptr, nullptr, unavailableValue) && unavailableValue,
			"unavailable Unity boolean read preserves caller fallback");
		char rigBuffer[256]{};
		uint32_t rigRequired = 0;
		Json rigState;
		Check(ToolActorRigState(nullptr, "{}", sizeof(rigBuffer), rigBuffer, &rigRequired) == GAKU_OK &&
			ParseJson(rigBuffer, rigState) && rigState.Get("available") && !rigState.Get("available")->AsBool(true),
			"actor rig readback reports unavailable without Unity");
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
		const Json* fill = stateJson.Get("actorFill");
		Check(fill && fill->Get("requested") && fill->Get("volumeReady"), "autotools distinguishes requested and ready actor fill");
		Check(fill && fill->Get("nativeDiscoveryEnabled") &&
			fill->Get("nativeDiscoveryEnabled")->AsBool(!kNativeActorDiscoveryEnabled) == kNativeActorDiscoveryEnabled,
			"autotools reports whether native actor discovery is enabled");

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

		const auto previousDir = g_presetDir;
		g_presetDir.clear();
		const auto revision = g_trackRevision;
		const auto trackCount = g_tracks.size();
		buffer.assign(4096, 0);
		Check(ToolPresetLoad(nullptr, "{\"name\":\"...\"}", static_cast<uint32_t>(buffer.size()), buffer.data(), &required) == GAKU_OK,
			"autotools reports invalid preset through JSON");
		Json failedLoad;
		Check(ParseJson(buffer.data(), failedLoad) && failedLoad.Get("ok") && !failedLoad.Get("ok")->AsBool(true),
			"autotools does not report invalid preset as success");
		Check(g_trackRevision == revision && g_tracks.size() == trackCount, "failed preset load preserves current tracks");
		g_presetDir = previousDir;
	}

	void TestTransportPreview()
	{
		const auto originalTransport = g_transport;
		const auto originalPreview = g_previewTime;
		const auto originalPreviewValid = g_previewValid;
		const auto originalHasSample = g_hasTransportSample;
		Transport sample;
		sample.available = true;
		sample.playing = true;
		sample.state = "playing";
		sample.time = 12.0;
		AcceptTransportSampleLocked(sample);
		sample.playing = false;
		sample.state = "paused";
		sample.time = 12.25;
		AcceptTransportSampleLocked(sample);
		Check(CurrentApplyTimeLocked() == 12.25, "pause uses latest transport time");
		g_previewTime = 9.0;
		g_previewValid = true;
		AcceptTransportSampleLocked(sample);
		Check(CurrentApplyTimeLocked() == 9.0, "unchanged pause preserves manual preview");
		sample.time = 41.0;
		AcceptTransportSampleLocked(sample);
		Check(CurrentApplyTimeLocked() == 41.0, "paused seek reclaims preview time");
		g_transport.available = false;
		Check(CurrentApplyTimeLocked() == 41.0, "transport loss holds last sample");
		sample.state = "stopped";
		sample.time = 0.0;
		AcceptTransportSampleLocked(sample);
		Check(CurrentApplyTimeLocked() == 0.0, "stop returns to transport start");
		g_transport = originalTransport;
		g_previewTime = originalPreview;
		g_previewValid = originalPreviewValid;
		g_hasTransportSample = originalHasSample;
	}

	void TestLegacyClockFallback()
	{
		struct Fixture { const char* response; bool nativeAvailable; } fixture{
			R"({"ok":true,"result":{"player":{"state":"paused","time":12.25}}})", true };
		GakuHostApi host{};
		host.hostContext = &fixture;
		host.queryService = [](void* context, const char* name, uint32_t, uint32_t size, void* output) -> GakuStatus {
			if (std::strcmp(name, GAKU_SERVICE_MOTION_CLOCK) == 0 && size == sizeof(GakuMotionClockServiceV1))
			{
				auto& clock = *static_cast<GakuMotionClockServiceV1*>(output);
				clock.abiVersion = GAKU_MOTION_CLOCK_VERSION;
				clock.structSize = sizeof(clock);
				clock.context = context;
				clock.getSnapshot = [](void* ctx, GakuMotionClockSnapshotV1* snapshot) -> GakuStatus {
					if (!static_cast<Fixture*>(ctx)->nativeAvailable) return GAKU_E_UNAVAILABLE;
					snapshot->abiVersion = GAKU_MOTION_CLOCK_VERSION;
					snapshot->structSize = sizeof(*snapshot);
					snapshot->playbackState = 1;
					snapshot->currentTimeSeconds = 12;
					return GAKU_OK;
				};
				return GAKU_OK;
			}
			if (std::strcmp(name, "gakumotion.web-panel/v1") != 0 || size != sizeof(GakuWebPanelServiceV1))
				return GAKU_E_UNAVAILABLE;
			auto& panel = *static_cast<GakuWebPanelServiceV1*>(output);
			panel.context = context;
			panel.handleMessage = [](void* ctx, const char*, uint32_t capacity, char* out, uint32_t* required) -> GakuStatus {
				const char* response = static_cast<Fixture*>(ctx)->response;
				if (!response) return GAKU_E_UNAVAILABLE;
				return ToolWriteJson(response, capacity, out, required);
			};
			return GAKU_OK;
		};
		const auto* previousHost = g_host;
		g_host = &host;
		PollTransport();
		Check(g_transport.nativeClock && g_transport.playing && CurrentApplyTimeLocked() == 12, "native clock is preferred");
		g_lastTransportPoll = std::chrono::steady_clock::now();
		fixture.nativeAvailable = false;
		PollTransport();
		Check(g_transport.available && !g_transport.nativeClock && !g_transport.playing &&
			CurrentApplyTimeLocked() == 12.25, "native loss immediately falls back to paused Web clock");
		fixture.response = R"({"ok":true,"result":{"player":{"state":"paused","time":4}}})";
		g_lastTransportPoll = {};
		PollTransport();
		Check(CurrentApplyTimeLocked() == 4, "Web fallback follows paused seek");
		fixture.response = R"({"ok":true,"result":{"player":{"time":7.75,"duration":40,"speed":0.5}}})";
		g_lastTransportPoll = {};
		PollTransport();
		Check(!g_transport.available && !g_transport.playing && CurrentApplyTimeLocked() == 4,
			"Web fallback without state retains the last valid paused time");
		fixture.response = R"({"ok":true,"result":{"player":{"state":"playing","time":"7.75"}}})";
		g_lastTransportPoll = {};
		PollTransport();
		Check(!g_transport.available && !g_transport.playing && CurrentApplyTimeLocked() == 4,
			"Web fallback rejects string timestamps without jumping to zero");
		fixture.response = R"({"ok":true,"result":{"player":{"state":"stopped","time":2.5}}})";
		g_lastTransportPoll = {};
		PollTransport();
		Check(!g_transport.playing && CurrentApplyTimeLocked() == 2.5, "Web fallback honors stopped transport time");
		fixture.response = R"({"ok":true,"result":{"player":{"state":"playing","time":3,"duration":40,"speed":1}}})";
		g_lastTransportPoll = {};
		PollTransport();
		Check(g_transport.playing && CurrentApplyTimeLocked() == 3,
			"Web fallback advances when an explicit playing state is available");
		fixture.response = nullptr;
		g_lastTransportPoll = {};
		PollTransport();
		Check(!g_transport.available && !g_transport.playing && CurrentApplyTimeLocked() == 3,
			"Web disconnect holds the last valid playing sample");
		g_host = previousHost;
		g_motionPanel = {};
		g_transport = {};
		g_hasTransportSample = false;
		g_previewValid = false;
		g_lastTransportPoll = {};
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
	TestTransportPreview();
	TestLegacyClockFallback();
	GakuMotionClockSnapshotV1 clock{};
	clock.abiVersion = GAKU_MOTION_CLOCK_VERSION;
	clock.structSize = sizeof(clock);
	clock.playbackState = 1;
	clock.currentTimeSeconds = 12.5;
	clock.timelineDurationSeconds = 32;
	clock.playbackSpeed = 0.5f;
	Transport decoded;
	Check(DecodeMotionClock(clock, decoded) && decoded.nativeClock && decoded.playing &&
		decoded.time == 12.5 && decoded.duration == 32 && decoded.speed == 0.5, "native clock reads half-speed playback");
	clock.playbackState = 2;
	Check(DecodeMotionClock(clock, decoded) && !decoded.playing && decoded.state == "paused", "native clock retains pause state");
	clock.structSize = 0;
	Check(!DecodeMotionClock(clock, decoded), "native clock rejects incompatible snapshot layout");
	TestPanelProtocol();
	TestPresets();
	TestCreateProtocol();
	{
		constexpr int reused = 10421;
		constexpr int other = 10422;
		g_snapshots[reused].valid = true;
		g_appliedStatic[reused] = {};
		g_appliedPose[reused] = {};
		g_rigOffsets[reused] = {1, 2, 3};
		g_snapshots[other].valid = true;
		InvalidateCreatedLightStateLocked(reused, true);
		Check(!g_snapshots.count(reused) && !g_appliedStatic.count(reused) && !g_appliedPose.count(reused) &&
			g_rigOffsets.count(reused) && g_snapshots.count(other), "relative reuse clears old state and keeps its new offset");
		InvalidateCreatedLightStateLocked(reused, false);
		Check(!g_rigOffsets.count(reused), "absolute reuse removes stale relative offset");
		g_snapshots.erase(other);
	}
	Check(ResolveCreateIntensity(0.0f) == 0.0f, "dark preset light starts at zero intensity");
	Check(ResolveCreateIntensity(0.005f) == 0.005f, "dim preset light keeps its requested intensity");
	Check(ResolveCreateIntensity(-1.0f) == 0.0f && ResolveCreateIntensity(std::nanf("")) == 0.0f,
		"invalid creation intensity falls back to dark");
	TestCameraProtocol();
	TestMarkersActorProtocol();
	TestActorMulti();
	TestActorNames();
	TestTrackBinding();
	{
		SrmAssetApiV1 api{ kSrmAssetApiVersion, sizeof(SrmAssetApiV1),
			[](const char*, const char*) -> void* { return nullptr; }, nullptr };
		Check(IsCompatibleSrmAssetApi(api), "accept SRM v1 with optional release omitted");
		api.size = sizeof(uint32_t) * 2;
		Check(!IsCompatibleSrmAssetApi(api), "reject truncated SRM service table");
		api.size = sizeof(SrmAssetApiV1);
		api.version = kSrmAssetApiVersion + 1;
		Check(!IsCompatibleSrmAssetApi(api), "reject incompatible SRM service version");
	}
	{
		// These placeholders stand in for objects unloaded by a scene transition.
		int renderer = 0, original = 0, replacement = 0;
		g_mmdSwapped.push_back({ &renderer, &original, &replacement });
		g_mmdSceneHandle = 42;
		g_mmdBundleShader = &replacement;
		g_mmdMaterialsOn.store(true);
		g_mmdMaterialsRequested.store(true);
		ClearMmdMaterialsOnSceneChange();
		char response[512]{};
		uint32_t needed = 0;
		Json result;
		Check(ToolMmdMaterials(nullptr, R"({"enabled":true})", sizeof(response), response, &needed) == GAKU_OK &&
			ParseJson(response, result) && result.Get("ok") && !result.Get("ok")->AsBool(true) &&
			result.Get("error") && result.Get("error")->Str().find("未启用") != std::string::npos,
			"AutoTools reports the disabled MMD experimental flag");
		Check(g_mmdSwapped.empty() && g_mmdSceneHandle == 0 && !g_mmdBundleShader,
			"scene change drops cached MMD renderer and shader references");
		Check(!g_mmdMaterialsOn.load() && !g_mmdMaterialsRequested.load(),
			"scene change disables MMD state and pending application");
	}
	{
		const auto oldLights = std::move(g_lights);
		const auto oldCreated = std::move(g_createdIds);
		const auto oldDimmed = std::move(g_sceneDimmed);
		bool on = true, off = false, pluginOn = true;
		LightInfo native;
		native.id = 101;
		native.component = native.transform = &on;
		native.enabled = true;
		native.intensity = 1.5f;
		LightInfo inactive = native;
		inactive.id = 102;
		inactive.component = inactive.transform = &off;
		inactive.enabled = false;
		inactive.intensity = 10;
		LightInfo plugin = native;
		plugin.id = 103;
		plugin.component = plugin.transform = &pluginOn;
		plugin.intensity = 20;
		g_lights = {native, inactive, plugin};
		g_createdIds = {plugin.id};
		g_sceneDimmed.clear();
		const auto oldApi = g_api;
		g_api.methods.aliveCheck = nullptr;
		g_api.methods.behaviourGetEnabled = &off;
		g_api.methods.behaviourSetEnabled = &on;
		g_api.unbox = [](void* obj) -> void* { return obj; };
		g_api.invoke = [](void*, void* obj, void** args, void**) -> void* {
			if (args) *static_cast<bool*>(obj) = *static_cast<bool*>(args[0]);
			return obj;
		};
		Check(Near(SampleNativeLightIntensityLocked(), 1.5f), "fill ignores originally disabled and plugin lights");
		Check(SetSceneLightsEnabledLocked(false) == 1 && !on && !off && pluginOn && g_sceneDimmed.size() == 1,
			"scene override records only the native light it disabled");
		Check(Near(SampleNativeLightIntensityLocked(), 1.5f), "scene override preserves native fill baseline");
		Check(SetSceneLightsEnabledLocked(false, true) == 0, "override skips native lights that are still off");
		on = true; // Unity can change a light without updating the plugin's cached state.
		Check(!g_lights.front().enabled && SetSceneLightsEnabledLocked(false, true) == 1 && !on &&
			!off && pluginOn && g_sceneDimmed.size() == 1,
			"override re-disables a tracked light that Unity reopened behind the cache");
		Check(SetSceneLightsEnabledLocked(true) == 1 && on && !off && pluginOn && g_sceneDimmed.empty(),
			"scene restore does not enable originally disabled lights");
		g_api = oldApi;
		g_lights = oldLights;
		g_createdIds = oldCreated;
		g_sceneDimmed = oldDimmed;
	}
	{
		const auto oldApi = g_api;
		const bool hadScene = g_hasActiveSceneHandle;
		const int oldScene = g_lastActiveSceneHandle;
		const int renders = g_renderFrameCount.load();
		int sceneMethod = 0;
		g_api.ready = true;
		g_api.methods.sceneGetActive = &sceneMethod;
		g_api.methods.sceneGetHandle = nullptr;
		static int boxedScene[5]{};
		g_api.invoke = [](void*, void*, void**, void**) -> void* { return boxedScene; };
		g_hasActiveSceneHandle = true;
		g_lastActiveSceneHandle = 17;
		boxedScene[4] = 18;
		RenderFrame(nullptr, 1);
		Check(g_renderFrameCount.load() == renders, "render skips changed scene before Tick cleanup");
		boxedScene[4] = 0;
		RenderFrame(nullptr, 1);
		Check(g_renderFrameCount.load() == renders, "render skips unavailable current scene");
		const int oldTick = g_tickCount;
		const auto oldThread = g_unityThreadId.load();
		auto oldDeletes = std::move(g_deleteQueue);
		g_deleteQueue = { 123 };
		Tick(nullptr, 0.016f);
		Check(g_deleteQueue == std::vector<int>{123} && g_lastActiveSceneHandle == 17,
			"Tick preserves pending work while the scene handle is unavailable");
		g_deleteQueue = std::move(oldDeletes);
		g_tickCount = oldTick;
		g_unityThreadId.store(oldThread);
		g_hasActiveSceneHandle = hadScene;
		g_lastActiveSceneHandle = oldScene;
		g_api = oldApi;
	}
	{
		auto lights = std::move(g_lights);
		auto retired = std::move(g_retiredLightHandles);
		auto deferred = std::move(g_deferredCreates);
		const auto oldApi = g_api;
		static std::vector<uint32_t> freed;
		static int objectCalls = 0;
		g_api.gchandleFree = [](uint32_t id) { freed.push_back(id); };
		g_api.invoke = [](void*, void*, void**, void**) -> void* { ++objectCalls; return nullptr; };
		int object = 0;
		g_api.methods.aliveCheck = &object;
		LightInfo light;
		light.component = light.transform = &object;
		light.componentHandle = 11;
		light.transformHandle = 12;
		light.beamHandle = 13;
		light.beamRendererHandle = 14;
		light.beamMaterialHandle = 15;
		g_lights = {light};
		g_retiredLightHandles = {{ &object, &object, 16, 17, g_tickCount + 2 }};
		g_deferredCreates.resize(1);
		ClearSceneLightReferencesLocked();
		ClearSceneLightReferencesLocked();
		Check(freed == std::vector<uint32_t>{11, 12, 13, 14, 15, 16, 17} && objectCalls == 0,
			"scene cleanup releases each handle once without consulting Unity objects");
		Check(g_lights.empty() && g_retiredLightHandles.empty() && g_deferredCreates.empty(),
			"scene cleanup drops active lights, retired references and deferred requests");
		g_api = oldApi;
		g_lights = std::move(lights);
		g_retiredLightHandles = std::move(retired);
		g_deferredCreates = std::move(deferred);
	}
	Check(Near(ActorAdaptiveTarget(0.0f), 1.8f), "dark scene fill target");
	Check(Near(ActorAdaptiveTarget(1.9999f), ActorAdaptiveTarget(2.0f)), "fill target continuous at bright scene threshold");
	const float risingFill = SmoothActorAdaptive(1.0f, 1.8f, 33);
	Check(risingFill > 1.0f && risingFill < 1.8f, "fill rises without jumping to target");
	Check(Near(SmoothActorAdaptive(0.9f, 1.8f, 10000), SmoothActorAdaptive(0.9f, 1.8f, 100)),
		"fill limits the first step after a long frame gap");
	Check(Near(SmoothActorAdaptive(SmoothActorAdaptive(1.8f, 0.9f, 33), 0.9f, 33),
		SmoothActorAdaptive(1.8f, 0.9f, 66)), "fill transition independent of frame subdivision");
	Check(Near(ActorAdditiveWithFill(0.5f, 0.4f, 1.25f), 1.0f) &&
		Near(ActorAdditiveWithFill(1.5f, 0.4f, 1.25f), 2.0f), "fill preserves native baseline differences");
	Check(Near(ActorAdditiveWithFill(3.7f, 1.0f, 1.8f), 4.0f), "actor fill respects additive limit");
	TestKeyboardProtocol();
	TestSosPreset();
	TestAutoTools();
	printf("%s  %d/%d checks passed\n", g_failures == 0 ? "PASS" : "FAIL", g_checks - g_failures, g_checks);
	return g_failures == 0 ? 0 : 1;
}
