#include "GkLiveEquipment.hpp"
#include <utility>
static constexpr char kLtmVersion[] = "0.12.0-beta.2";
#include <unordered_map>
#include "Stage2Policy.hpp"
#include "GakuStageApi.h"
#include <array>
#include <limits>
// GakuLTM — 学偶 Live 灯光台
// 独立 GakuLoader 插件：枚举场景里的 UnityEngine.Light，按 GakuMotion 的播放时间
// 对选定灯光做关键帧驱动（开关 / 位置 / 朝向），并保存/载入灯光预设。
//
// 设计要点：
//   * 所有 IL2CPP 调用只在 Unity 主线程（onTick / 渲染帧回调）发生；
//     Web 面板线程只读写模型数据并置标志位。
//   * 首次改动某盏灯前记录原始快照，复位时按快照还原。
//   * 时间来源：优先 GakuMotion 原生时钟，旧版回退到 Web 面板的 state.get。
//     没有 GakuMotion 时退化为手动预览时间。

#include "GakuPlugin.h"
#include "GakuPluginMetadata.h"
#include "GakuWebPanel.h"
#include "GakuAutoToolsRegistry.h"
#include "GakuMotionClock.h"
#include "GakuStageLightingState.h"
#include "GakuStageLightingLease.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <climits>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <set>
#include <string>
#include <vector>

namespace
{
	constexpr const char* kPluginId = "gakultm";
	constexpr double kPi = 3.14159265358979323846;

	// ------------------------------------------------------------------ log
	std::wstring ModuleDirectory()
	{
		wchar_t path[MAX_PATH]{};
		HMODULE self = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&ModuleDirectory), &self);
		GetModuleFileNameW(self, path, MAX_PATH);
		std::wstring dir(path);
		const size_t slash = dir.find_last_of(L"\\/");
		if (slash != std::wstring::npos) dir.resize(slash + 1);
		return dir;
	}

	void Log(const char* format, ...)
	{
		static std::mutex mutex;
		std::lock_guard<std::mutex> lock(mutex);
		static const std::wstring path = ModuleDirectory() + L"GakuLTM.log";
		// Rotate only our active log. Keep its previous generation, including crash breadcrumbs.
		static ULONGLONG nextSizeCheck = 0;
		const ULONGLONG now = GetTickCount64();
		if (now >= nextSizeCheck)
		{
			nextSizeCheck = now + 5000;
			WIN32_FILE_ATTRIBUTE_DATA attrs{};
			if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attrs) &&
				(attrs.nFileSizeHigh != 0 || attrs.nFileSizeLow >= 8u * 1024u * 1024u))
			{
				static const std::wstring backup = path + L".1";
				MoveFileExW(path.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
			}
		}
		FILE* file = _wfopen(path.c_str(), L"a");
		if (!file) return;
		SYSTEMTIME time{};
		GetLocalTime(&time);
		fprintf(file, "%02d:%02d:%02d.%03d ", time.wHour, time.wMinute, time.wSecond, time.wMilliseconds);
		va_list args;
		va_start(args, format);
		vfprintf(file, format, args);
		va_end(args);
		fputc('\n', file);
		fclose(file);
	}

	// ----------------------------------------------------------------- json
	std::string JsonEscape(const std::string& text)
	{
		std::string out;
		out.reserve(text.size() + 8);
		for (unsigned char c : text)
		{
			switch (c)
			{
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20) { char buf[8]; snprintf(buf, sizeof(buf), "\\u%04x", c); out += buf; }
				else out += static_cast<char>(c);
			}
		}
		return out;
	}

	std::string JsonNumber(double value, int precision = 6)	{
		char buffer[64]{};
		snprintf(buffer, sizeof(buffer), "%.*g", precision, value);
		if (strstr(buffer, "nan") || strstr(buffer, "inf")) return "0";
		return buffer;
	}

	std::wstring WideFromUtf8(const std::string& value)
	{
		if (value.empty()) return {};
		const int chars = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
		if (chars <= 0) return {};
		std::wstring out(static_cast<size_t>(chars), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), out.data(), chars);
		return out;
	}

	std::string Utf8FromWide(const std::wstring& value)
	{
		if (value.empty()) return {};
		const int bytes = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
		if (bytes <= 0) return {};
		std::string out(static_cast<size_t>(bytes), '\0');
		WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), out.data(), bytes, nullptr, nullptr);
		return out;
	}

	#include "Json.inl"

	// ----------------------------------------------------------------- types
	struct Vec3 { float x = 0, y = 0, z = 0; };
	struct Quat { float x = 0, y = 0, z = 0, w = 1; };
	struct Color { float r = 1, g = 1, b = 1, a = 1; };

	constexpr float kDeg2Rad = static_cast<float>(kPi / 180.0);
	constexpr float kRad2Deg = static_cast<float>(180.0 / kPi);

	Quat Multiply(const Quat& a, const Quat& b)
	{
		return Quat{
			a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
			a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
			a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
			a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
	}

	// Unity 的 Euler 顺序为 Z → X → Y，即 q = qy * qx * qz。
	Quat EulerToQuat(const Vec3& euler)
	{
		const float hx = euler.x * kDeg2Rad * 0.5f;
		const float hy = euler.y * kDeg2Rad * 0.5f;
		const float hz = euler.z * kDeg2Rad * 0.5f;
		const Quat qx{ sinf(hx), 0, 0, cosf(hx) };
		const Quat qy{ 0, sinf(hy), 0, cosf(hy) };
		const Quat qz{ 0, 0, sinf(hz), cosf(hz) };
		return Multiply(Multiply(qy, qx), qz);
	}

	Quat Slerp(const Quat& a, Quat b, float t)
	{
		float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
		if (dot < 0) { b = Quat{ -b.x, -b.y, -b.z, -b.w }; dot = -dot; }
		if (dot > 0.9995f)
		{
			Quat out{ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t };
			const float length = sqrtf(out.x * out.x + out.y * out.y + out.z * out.z + out.w * out.w);
			if (length > 1e-6f) { out.x /= length; out.y /= length; out.z /= length; out.w /= length; }
			return out;
		}
		const float theta = acosf(std::clamp(dot, -1.0f, 1.0f));
		const float sinTheta = sinf(theta);
		const float wa = sinf((1 - t) * theta) / sinTheta;
		const float wb = sinf(t * theta) / sinTheta;
		return Quat{ a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb };
	}

	// ----------------------------------------------------------------- il2cpp
	using FnDomainGet = void* (*)();
	using FnDomainAssemblies = void** (*)(void*, size_t*);
	using FnAssemblyImage = void* (*)(void*);
	using FnImageName = const char* (*)(void*);
	using FnClassFromName = void* (*)(void*, const char*, const char*);
	using FnMethodFromName = void* (*)(void*, const char*, int);
	using FnInvoke = void* (*)(void*, void*, void**, void**);
	using FnClassType = void* (*)(void*);
	using FnTypeObject = void* (*)(void*);
	using FnArrayLength = uintptr_t (*)(void*);
	using FnArrayNew = void* (*)(void*, size_t);
	using FnUnbox = void* (*)(void*);
	using FnObjectNew = void* (*)(void*);
	using FnStringNew = void* (*)(const char*);
	using FnObjectClass = void* (*)(void*);
	using FnClassParent = void* (*)(void*);
	using FnFindField = void* (*)(void*, const char*);
	using FnFieldType = void* (*)(void*);
	using FnFieldFlags = uint32_t (*)(void*);
	using FnFieldOffset = int (*)(void*);
	using FnFieldGetValue = void (*)(void*, void*, void*);
	using FnFieldSetValue = void (*)(void*, void*, void*);
	using FnTypeCode = int (*)(void*);
	using FnGchandleNew = uint32_t (*)(void*, bool);
	using FnGchandleFree = void (*)(uint32_t);

	struct Methods
	{
		void* findAll = nullptr;
		void* typeGetType = nullptr; // System.Type.GetType(string, bool)
		void* getName = nullptr;
		void* instanceId = nullptr;
		void* componentGo = nullptr;
		void* componentTransform = nullptr;
		void* behaviourGetEnabled = nullptr;
		void* behaviourSetEnabled = nullptr;
		void* lightGetType = nullptr;
		void* lightGetColor = nullptr;
		void* lightSetColor = nullptr;
		void* lightGetIntensity = nullptr;
		void* lightSetIntensity = nullptr;
		void* lightGetRange = nullptr;
		void* lightSetRange = nullptr;
		void* lightGetSpotAngle = nullptr;
		void* lightSetSpotAngle = nullptr;
		void* transformGetPosition = nullptr;
		void* transformSetPosition = nullptr;
		void* transformGetEuler = nullptr;
		void* transformSetRotation = nullptr;
		void* transformGetParent = nullptr;
		void* gameObjectGetActive = nullptr;
		void* aliveCheck = nullptr;
		void* goCtor = nullptr;
		void* instantiate = nullptr;
		void* addComponent = nullptr;
		void* goGetLayer = nullptr;
		void* goSetLayer = nullptr;
		void* getComponent = nullptr;
		void* sceneGetActive = nullptr;
		void* sceneGetHandle = nullptr;
		void* sceneGetRoots = nullptr;
		void* gameObjectGetScene = nullptr;
		void* cameraAllCameras = nullptr;
		void* rendererGetBounds = nullptr;
		void* transformGetChildCount = nullptr;
		void* transformGetChild = nullptr;
		void* destroyObject = nullptr;
		void* gameObjectGetTransform = nullptr;
		void* lightSetType = nullptr;
		void* lightSetShadows = nullptr;
		void* lightSetRenderingLayerMask = nullptr;
		void* lightGetRenderingLayerMask = nullptr;
		void* lightGetCullingMask = nullptr;
		void* cameraMain = nullptr;
		void* cameraGetFov = nullptr;
		void* cameraGetDepth = nullptr;
		void* cameraGetCurrent = nullptr;
		void* createPrimitive = nullptr;
		void* transformSetLocalScale = nullptr;
		void* rendererSetSharedMaterial = nullptr;
		void* shaderFind = nullptr;
		void* materialCtor = nullptr;
		void* rendererSetEnabled = nullptr;
		void* materialSetShader = nullptr;
		void* materialSetTexture = nullptr;
		void* materialSetMainTexture = nullptr;
		void* meshSetVertices = nullptr;
		void* meshSetColors = nullptr;
		void* meshSetTriangles = nullptr;
		void* meshSetUV = nullptr;
		void* meshFilterSetSharedMesh = nullptr;
		void* textureCtor = nullptr;
		void* textureSetPixels = nullptr;
		void* textureApply = nullptr;
		void* materialSetColor = nullptr;
		void* objectSetName = nullptr;
		void* setActive = nullptr;
		void* transformGetRotation = nullptr;
		void* urpSetLightLayerMask = nullptr;
	};

	struct Api
	{
		bool ready = false;
		bool failed = false;
		FnInvoke invoke = nullptr;
		FnMethodFromName methodFromName = nullptr;
		FnUnbox unbox = nullptr;
		FnObjectNew objectNew = nullptr;
		FnStringNew stringNew = nullptr;
		FnArrayLength arrayLength = nullptr;
		FnArrayNew arrayNew = nullptr;
		FnObjectClass objectClassOf = nullptr;
		FnClassParent classParent = nullptr;
		FnFindField findField = nullptr;
		FnFieldType fieldType = nullptr;
		FnFieldFlags fieldFlags = nullptr;
		FnFieldOffset fieldOffset = nullptr;
		FnFieldGetValue fieldGetValue = nullptr;
		FnFieldSetValue fieldSetValue = nullptr;
		FnTypeCode typeCodeOf = nullptr;
		FnGchandleNew gchandleNew = nullptr;
		FnGchandleFree gchandleFree = nullptr;
		void* objectClass = nullptr;
		void* componentClass = nullptr;
		void* behaviourClass = nullptr;
		void* gameObjectClass = nullptr;
		void* transformClass = nullptr;
		void* lightClass = nullptr;
		void* sceneManagerClass = nullptr;
		void* sceneClass = nullptr;
		void* cameraClass = nullptr;
		void* cameraTypeObject = nullptr;
		void* volumeClass = nullptr;
		void* volumeTypeObject = nullptr;
		void* shaderTypeObject = nullptr;
		void* actorLightClass = nullptr;
		void* actorLightTypeObject = nullptr;
		void* ambientGetIntensity = nullptr;
		void* ambientSetIntensity = nullptr;
		void* shaderClass = nullptr;
		void* materialClass = nullptr;
		void* rendererClass = nullptr;
		void* rendererTypeObject = nullptr;
		void* meshClass = nullptr;
		void* meshFilterClass = nullptr;
		void* meshRendererClass = nullptr;
		void* meshFilterTypeObject = nullptr;
		void* meshRendererTypeObject = nullptr;
		void* texture2DClass = nullptr;
		void* texture2DTypeObject = nullptr;
		void* vector3Class = nullptr;
		void* vector2Class = nullptr;
		void* colorClass = nullptr;
		void* int32Class = nullptr;
		void* lightTypeObject = nullptr;
		void* gameObjectTypeObject = nullptr;
		void* urpLightClass = nullptr;
		void* urpLightTypeObject = nullptr;
		void* scriptableObjectClass = nullptr;
		void* volumeProfileClass = nullptr;
		void* volumeProfileTypeObject = nullptr;
		void* urpCameraDataClass = nullptr;
		void* urpCameraDataTypeObject = nullptr;
		Methods methods;
	};

	Api g_api;
	// ---- GakuSRM 资源服务（gakusrm.assets/v1）----
	constexpr const char* kSrmAssetService = "gakusrm.assets/v1";
	constexpr uint32_t kSrmAssetApiVersion = 1;
	struct SrmAssetApiV1
	{
		uint32_t version;
		uint32_t size;
		void* (*loadShader)(const char* bundlePathUtf8, const char* assetNameUtf8);
		void (*releaseBundle)(const char* bundlePathUtf8);
	};
	bool IsCompatibleSrmAssetApi(const SrmAssetApiV1& api)
	{
		return api.version == kSrmAssetApiVersion && api.size >= sizeof(SrmAssetApiV1) && api.loadShader;
	}

	SrmAssetApiV1 g_srmAssets{};
	std::atomic<float> g_mmdRimPower = 0.0f;      // 0 = use material default
	std::atomic<float> g_mmdRimStrength = 0.8f;
	std::atomic<float> g_mmdAmbient = 0.35f;      // 环境光强度（默认给到 0.35，避免暗场全黑）
	std::atomic<float> g_mmdFillScale = -1.0f;
	bool g_srmAssetsQueried = false;

	void** g_assemblies = nullptr;
	size_t g_assemblyCount = 0;
	// 外部 AssetBundle（MMD 材质）加载
	void* g_mmdBundleShader = nullptr;
	bool g_mmdBundleTried = false;
	void* g_mmdBundleRequest = nullptr;
	void* g_mmdBundle = nullptr;
	bool g_mmdBundleExtracted = false;
	int g_mmdSwapOnlyIndex = -1;   // >=0 时只替换该索引的渲染器（分级验证用）
	std::atomic<bool> g_mmdBundleLoadAllowed{ false };   // 引擎侧 AssetBundle API 均不可用（含异步不完成）
	FnClassFromName g_classFromName = nullptr;
	FnAssemblyImage g_assemblyImage = nullptr;
	FnImageName g_imageName = nullptr;

	void* FindClassInImages(FnClassFromName classFromName, void** assemblies, size_t count,
		FnAssemblyImage assemblyImage, FnImageName imageName, const char* assembly, const char* nameSpace, const char* name)
	{
		for (size_t i = 0; i < count; ++i)
		{
			if (!assemblies[i]) continue;
			void* image = assemblyImage(assemblies[i]);
			const char* current = image ? imageName(image) : nullptr;
			if (!current || strcmp(current, assembly) != 0) continue;
			if (void* klass = classFromName(image, nameSpace, name)) return klass;
		}
		return nullptr;
	}

	// 游戏内自定义渲染组件不一定被编译进预期的 URP 程序集；精确程序集查找失败时，
	// 在当前域所有已加载程序集里按 namespace + class name 回退查找。
	void* FindClassInAnyImage(FnClassFromName classFromName, void** assemblies, size_t count,
		FnAssemblyImage assemblyImage, const char* nameSpace, const char* name)
	{
		for (size_t i = 0; i < count; ++i)
		{
			if (!assemblies[i]) continue;
			void* image = assemblyImage(assemblies[i]);
			if (image) if (void* klass = classFromName(image, nameSpace, name)) return klass;
		}
		return nullptr;
	}

	bool IsClassOrSubclass(void* klass, void* expected)
	{
		if (!klass || !expected || !g_api.classParent) return klass == expected;
		for (int depth = 0; klass && depth < 16; ++depth)
		{
			if (klass == expected) return true;
			klass = g_api.classParent(klass);
		}
		return false;
	}

	void* Method(void* klass, const char* name, int parameterCount)
	{
		if (!klass || !g_api.methodFromName) return nullptr;
		return g_api.methodFromName(klass, name, parameterCount);
	}

	struct Invocation
	{
		void* value = nullptr;
		bool ok = false;
	};

	// il2cpp_runtime_invoke 的参数顺序是 (MethodInfo*, obj, params, exception)，
	// 与 GakuMotion 的 FaceRuntime::invoke 一致；顺序写反会直接把对象当方法指针用。
	Invocation InvokeEx(void* target, void* method, void** args)
	{
		Invocation result;
		if (!method || !g_api.invoke) return result;
		void* exception = nullptr;
		try
		{
			result.value = g_api.invoke(method, target, args, &exception);
			result.ok = exception == nullptr;
		}
		catch (...)
		{
			Log("[LTM] native exception in invoke");
			result.ok = false;
		}
		if (!result.ok)
		{
			static std::mutex logMutex;
			static ULONGLONG lastLog = 0;
			static int suppressed = 0;
			const ULONGLONG now = GetTickCount64();
			std::lock_guard<std::mutex> lock(logMutex);
			++suppressed;
			if (now - lastLog > 2000)
			{
				Log("[LTM] managed exception in invoke (%d in %llums)", suppressed, static_cast<unsigned long long>(now - lastLog));
				suppressed = 0;
				lastLog = now;
			}
		}
		return result;
	}

	// 所有托管实例/静态方法统一经 runtime_invoke 调用，避免直接函数指针
	// 假设 IL2CPP 隐藏 MethodInfo 参数及值类型 ABI。值类型参数由调用方提供其原始数据。
	bool InvokeOk(void* target, void* method, void** args)
	{
		if (!method) return false;
		if (method == g_api.ambientGetIntensity)
		{
			const Invocation result = InvokeEx(nullptr, method, nullptr);
			if (!result.ok || !result.value || !g_api.unbox || !args || !args[0]) return false;
			const float* value = static_cast<const float*>(g_api.unbox(result.value));
			if (!value) return false;
			*static_cast<float*>(args[0]) = *value;
			return true;
		}
		return InvokeEx(target, method, args).ok;
	}

	bool TryReadBool(void* method, void* target, bool& value)
	{
		const Invocation result = InvokeEx(target, method, nullptr);
		if (!result.ok || !result.value || !g_api.unbox) return false;
		const auto* data = static_cast<const unsigned char*>(g_api.unbox(result.value));
		if (!data) return false;
		value = *data != 0;
		return true;
	}

	bool ReadBool(void* method, void* target, bool fallback)
	{
		TryReadBool(method, target, fallback);
		return fallback;
	}

	void* TransformOf(void* go)
	{
		if (!go || !g_api.methods.gameObjectGetTransform) return nullptr;
		return InvokeEx(go, g_api.methods.gameObjectGetTransform, nullptr).value;
	}

	bool ReadInt(void* method, void* target, int& out)
	{
		const Invocation result = InvokeEx(target, method, nullptr);
		if (!result.ok || !result.value || !g_api.unbox) return false;
		const auto* data = static_cast<const int*>(g_api.unbox(result.value));
		if (!data) return false;
		out = *data;
		return true;
	}

	bool ReadFloat(void* method, void* target, float& out)
	{
		const Invocation result = InvokeEx(target, method, nullptr);
		if (!result.ok || !result.value || !g_api.unbox) return false;
		const auto* data = static_cast<const float*>(g_api.unbox(result.value));
		if (!data) return false;
		out = *data;
		return true;
	}

	bool ReadVec3(void* method, void* target, Vec3& out)
	{
		const Invocation result = InvokeEx(target, method, nullptr);
		if (!result.ok || !result.value || !g_api.unbox) return false;
		const auto* data = static_cast<const float*>(g_api.unbox(result.value));
		if (!data) return false;
		out = Vec3{ data[0], data[1], data[2] };
		return true;
	}

	bool ReadColor(void* method, void* target, Color& out)
	{
		const Invocation result = InvokeEx(target, method, nullptr);
		if (!result.ok || !result.value || !g_api.unbox) return false;
		const auto* data = static_cast<const float*>(g_api.unbox(result.value));
		if (!data) return false;
		out = Color{ data[0], data[1], data[2], data[3] };
		return true;
	}

	// 直接读 Il2CppString（length@0x10, chars@0x14），不经过 Object.get_name。
	std::string ManagedString(void* string)
	{
		if (!string) return {};
		const int length = *reinterpret_cast<int*>(static_cast<char*>(string) + 0x10);
		const wchar_t* chars = reinterpret_cast<const wchar_t*>(static_cast<char*>(string) + 0x14);
		if (length <= 0 || !chars) return {};
		const int bytes = WideCharToMultiByte(CP_UTF8, 0, chars, length, nullptr, 0, nullptr, nullptr);
		if (bytes <= 0) return {};
		std::string out(static_cast<size_t>(bytes), '\0');
		WideCharToMultiByte(CP_UTF8, 0, chars, length, out.data(), bytes, nullptr, nullptr);
		return out;
	}

	std::string GetName(void* object)
	{
		if (!object || !g_api.methods.getName) return {};
		const Invocation name = InvokeEx(object, g_api.methods.getName, nullptr);
		void* string = (name.ok && name.value) ? name.value : nullptr;
		if (!string) return {};
		const int length = *reinterpret_cast<int*>(static_cast<char*>(string) + 0x10);
		const wchar_t* chars = reinterpret_cast<const wchar_t*>(static_cast<char*>(string) + 0x14);
		if (length <= 0 || !chars) return {};
		const int bytes = WideCharToMultiByte(CP_UTF8, 0, chars, length, nullptr, 0, nullptr, nullptr);
		if (bytes <= 0) return {};
		std::string out(static_cast<size_t>(bytes), '\0');
		WideCharToMultiByte(CP_UTF8, 0, chars, length, out.data(), bytes, nullptr, nullptr);
		return out;
	}

	int GetInstanceId(void* object)
	{
		if (!object || !g_api.methods.instanceId) return 0;
		const Invocation result = InvokeEx(object, g_api.methods.instanceId, nullptr);
		if (!result.ok || !result.value || !g_api.unbox) return 0;
		const int* data = static_cast<const int*>(g_api.unbox(result.value));
		return data ? *data : 0;
	}

	void* GetParentTransform(void* transform)
	{
		if (!transform || !g_api.methods.transformGetParent) return nullptr;
		const Invocation result = InvokeEx(transform, g_api.methods.transformGetParent, nullptr);
		return (result.ok && result.value) ? result.value : nullptr;
	}

	void* GetGameObject(void* component)
	{
		if (!component || !g_api.methods.componentGo) return nullptr;
		const Invocation go = InvokeEx(component, g_api.methods.componentGo, nullptr);
		return (go.ok && go.value) ? go.value : nullptr;
	}

	std::string BuildPath(void* transform)
	{
		std::string path;
		void* current = transform;
		for (int depth = 0; current && depth < 12; ++depth)
		{
			void* go = GetGameObject(current);
			const std::string name = go ? GetName(go) : std::string();
			if (!name.empty())
			{
				if (path.empty()) path = name;
				else path = name + "/" + path;
			}
			current = GetParentTransform(current);
		}
		return path;
	}

	bool ReadQuat(void* method, void* target, Quat& out)
	{
		const Invocation result = InvokeEx(target, method, nullptr);
		if (!result.ok || !result.value || !g_api.unbox) return false;
		const auto* data = static_cast<const float*>(g_api.unbox(result.value));
		if (!data) return false;
		out = Quat{ data[0], data[1], data[2], data[3] };
		return true;
	}

	Vec3 RotateVector(const Quat& rotation, const Vec3& value)
	{
		// v' = q * v * q^-1（q 为单位四元数，取共轭即逆）
		const Quat conjugate{ -rotation.x, -rotation.y, -rotation.z, rotation.w };
		const Quat pure{ value.x, value.y, value.z, 0 };
		const Quat rotated = Multiply(Multiply(rotation, pure), conjugate);
		return Vec3{ rotated.x, rotated.y, rotated.z };
	}

	bool InitializeApi()
	{
		if (g_api.ready) return true;
		if (g_api.failed) return false;
		HMODULE module = GetModuleHandleA("GameAssembly.dll");
		if (!module)
		{
			return false;
		}
		const auto exportOf = [module](const char* name) { return GetProcAddress(module, name); };
		FnDomainGet domainGet = reinterpret_cast<FnDomainGet>(exportOf("il2cpp_domain_get"));
		FnDomainAssemblies domainAssemblies = reinterpret_cast<FnDomainAssemblies>(exportOf("il2cpp_domain_get_assemblies"));
		FnAssemblyImage assemblyImage = reinterpret_cast<FnAssemblyImage>(exportOf("il2cpp_assembly_get_image"));
		FnImageName imageName = reinterpret_cast<FnImageName>(exportOf("il2cpp_image_get_name"));
		FnClassFromName classFromName = reinterpret_cast<FnClassFromName>(exportOf("il2cpp_class_from_name"));
		g_classFromName = classFromName; g_assemblyImage = assemblyImage; g_imageName = imageName;
		g_api.invoke = reinterpret_cast<FnInvoke>(exportOf("il2cpp_runtime_invoke"));
		g_api.methodFromName = reinterpret_cast<FnMethodFromName>(exportOf("il2cpp_class_get_method_from_name"));
		FnClassType classType = reinterpret_cast<FnClassType>(exportOf("il2cpp_class_get_type"));
		FnTypeObject typeObject = reinterpret_cast<FnTypeObject>(exportOf("il2cpp_type_get_object"));
		FnArrayLength arrayLength = reinterpret_cast<FnArrayLength>(exportOf("il2cpp_array_length"));
		g_api.arrayNew = reinterpret_cast<FnArrayNew>(exportOf("il2cpp_array_new"));
		g_api.unbox = reinterpret_cast<FnUnbox>(exportOf("il2cpp_object_unbox"));
		g_api.arrayLength = arrayLength;
		g_api.objectClassOf = reinterpret_cast<FnObjectClass>(exportOf("il2cpp_object_get_class"));
		g_api.classParent = reinterpret_cast<FnClassParent>(exportOf("il2cpp_class_get_parent"));
		g_api.findField = reinterpret_cast<FnFindField>(exportOf("il2cpp_class_get_field_from_name"));
		g_api.fieldType = reinterpret_cast<FnFieldType>(exportOf("il2cpp_field_get_type"));
		g_api.fieldFlags = reinterpret_cast<FnFieldFlags>(exportOf("il2cpp_field_get_flags"));
		g_api.fieldOffset = reinterpret_cast<FnFieldOffset>(exportOf("il2cpp_field_get_offset"));
		g_api.fieldGetValue = reinterpret_cast<FnFieldGetValue>(exportOf("il2cpp_field_get_value"));
		g_api.fieldSetValue = reinterpret_cast<FnFieldSetValue>(exportOf("il2cpp_field_set_value"));
		g_api.typeCodeOf = reinterpret_cast<FnTypeCode>(exportOf("il2cpp_type_get_type"));
		// v0.9.45：与 v0.8.2 对齐，全面停用 GCHandle。
		// 本作受保护 GameAssembly 上，对扫描/轨道对象建句柄会在 GC 页校验处崩溃
		// （GameAssembly+0x94099B, `cmp byte [page+0x20],4`）。
		g_api.gchandleNew = nullptr;
		g_api.gchandleFree = nullptr;
		g_api.objectNew = reinterpret_cast<FnObjectNew>(exportOf("il2cpp_object_new"));
		g_api.stringNew = reinterpret_cast<FnStringNew>(exportOf("il2cpp_string_new"));
		if (!domainGet || !domainAssemblies || !assemblyImage || !imageName || !classFromName ||
			!g_api.invoke || !g_api.methodFromName || !classType || !typeObject || !arrayLength || !g_api.unbox)
		{
			Log("[LTM] il2cpp exports missing");
			g_api.failed = true;
			return false;
		}
		void* domain = domainGet();
		if (!domain) return false;
		size_t count = 0;
		void** assemblies = domainAssemblies(domain, &count);
		g_assemblies = assemblies; g_assemblyCount = count;
		if (!assemblies || count == 0) return false;

		g_api.objectClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Object");
		g_api.componentClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Component");
		g_api.behaviourClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Behaviour");
		g_api.gameObjectClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "GameObject");
		g_api.transformClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Transform");
		g_api.lightClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Light");
		g_api.rendererClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Renderer");
		if (!g_api.objectClass || !g_api.gameObjectClass || !g_api.transformClass || !g_api.lightClass)
		{
			Log("[LTM] light classes missing object=%p light=%p", g_api.objectClass, g_api.lightClass);
			return false;
		}

		Methods& m = g_api.methods;
		{
			void* typeClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
				"mscorlib.dll", "System", "Type");
			if (typeClass) m.typeGetType = Method(typeClass, "GetType", 2);
		}
		m.findAll = Method(g_api.objectClass, "FindObjectsOfType", 2);
		m.getName = Method(g_api.objectClass, "get_name", 0);
		m.instanceId = Method(g_api.objectClass, "GetInstanceID", 0);
		m.componentGo = Method(g_api.componentClass, "get_gameObject", 0);
		m.componentTransform = Method(g_api.componentClass, "get_transform", 0);
		m.behaviourGetEnabled = Method(g_api.behaviourClass, "get_enabled", 0);
		m.behaviourSetEnabled = Method(g_api.behaviourClass, "set_enabled", 1);
		m.lightGetType = Method(g_api.lightClass, "get_type", 0);
		m.lightGetColor = Method(g_api.lightClass, "get_color", 0);
		m.lightSetColor = Method(g_api.lightClass, "set_color", 1);
		m.lightGetIntensity = Method(g_api.lightClass, "get_intensity", 0);
		m.lightSetIntensity = Method(g_api.lightClass, "set_intensity", 1);
		m.lightGetRange = Method(g_api.lightClass, "get_range", 0);
		m.lightSetRange = Method(g_api.lightClass, "set_range", 1);
		m.lightGetSpotAngle = Method(g_api.lightClass, "get_spotAngle", 0);
		m.lightSetSpotAngle = Method(g_api.lightClass, "set_spotAngle", 1);
		m.transformGetPosition = Method(g_api.transformClass, "get_position", 0);
		m.transformSetPosition = Method(g_api.transformClass, "set_position", 1);
		m.transformGetEuler = Method(g_api.transformClass, "get_eulerAngles", 0);
		m.transformSetRotation = Method(g_api.transformClass, "set_rotation", 1);
		m.transformGetParent = Method(g_api.transformClass, "get_parent", 0);
		m.gameObjectGetActive = Method(g_api.gameObjectClass, "get_activeSelf", 0);
		m.aliveCheck = Method(g_api.objectClass, "op_Implicit", 1);
		m.goCtor = Method(g_api.gameObjectClass, ".ctor", 1);
		m.instantiate = Method(g_api.objectClass, "Instantiate", 1);
		m.addComponent = Method(g_api.gameObjectClass, "AddComponent", 1);
		m.goGetLayer = Method(g_api.gameObjectClass, "get_layer", 0);
		m.goSetLayer = Method(g_api.gameObjectClass, "set_layer", 1);
		m.getComponent = Method(g_api.gameObjectClass, "GetComponent", 1);
		// 这些类此前只声明了字段、没有实际解析，导致 hierarchy 遍历无法优先使用 SceneManager。
		g_api.sceneManagerClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine.SceneManagement", "SceneManager");
		if (!g_api.sceneManagerClass)
			g_api.sceneManagerClass = FindClassInAnyImage(classFromName, assemblies, count, assemblyImage,
			"UnityEngine.SceneManagement", "SceneManager");
		g_api.sceneClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine.SceneManagement", "Scene");
		if (!g_api.sceneClass)
			g_api.sceneClass = FindClassInAnyImage(classFromName, assemblies, count, assemblyImage,
			"UnityEngine.SceneManagement", "Scene");
		if (g_api.sceneManagerClass) m.sceneGetActive = Method(g_api.sceneManagerClass, "GetActiveScene", 0);
		if (g_api.sceneClass) m.sceneGetHandle = Method(g_api.sceneClass, "get_handle", 0);
		if (g_api.sceneClass) m.sceneGetRoots = Method(g_api.sceneClass, "GetRootGameObjects", 0);
		Log("[LTM] scene api manager=%p getActive=%p scene=%p getRoots=%p",
			g_api.sceneManagerClass, m.sceneGetActive, g_api.sceneClass, m.sceneGetRoots);
		m.gameObjectGetScene = Method(g_api.gameObjectClass, "get_scene", 0);
		if (g_api.cameraClass) m.cameraAllCameras = Method(g_api.cameraClass, "get_allCameras", 0);
		m.transformGetChildCount = Method(g_api.transformClass, "get_childCount", 0);
		m.transformGetChild = Method(g_api.transformClass, "GetChild", 1);
		if (g_api.rendererClass) m.rendererGetBounds = Method(g_api.rendererClass, "get_bounds", 0);
		m.destroyObject = Method(g_api.objectClass, "Destroy", 1);
		m.gameObjectGetTransform = Method(g_api.gameObjectClass, "get_transform", 0);
		m.lightSetType = Method(g_api.lightClass, "set_type", 1);
		m.lightSetShadows = Method(g_api.lightClass, "set_shadows", 1);
		m.lightSetRenderingLayerMask = Method(g_api.lightClass, "set_renderingLayerMask", 1);
		m.lightGetRenderingLayerMask = Method(g_api.lightClass, "get_renderingLayerMask", 0);
		m.lightGetCullingMask = Method(g_api.lightClass, "get_cullingMask", 0);
		m.transformGetRotation = Method(g_api.transformClass, "get_rotation", 0);
		g_api.cameraClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Camera");
		if (g_api.cameraClass)
		{
			m.cameraMain = Method(g_api.cameraClass, "get_main", 0);
			m.cameraGetFov = Method(g_api.cameraClass, "get_fieldOfView", 0);
			m.cameraGetDepth = Method(g_api.cameraClass, "get_depth", 0);
			m.cameraGetCurrent = Method(g_api.cameraClass, "get_current", 0);
		}
		g_api.urpLightClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"Unity.RenderPipelines.Universal.Runtime.dll", "UnityEngine.Rendering.Universal", "UniversalAdditionalLightData");
		if (g_api.urpLightClass)
		{
			m.urpSetLightLayerMask = Method(g_api.urpLightClass, "set_lightLayerMask", 1);
			if (!m.urpSetLightLayerMask) m.urpSetLightLayerMask = Method(g_api.urpLightClass, "set_lightLayerMask", 0);
		}
		if (!m.findAll || !m.getName || !m.instanceId || !m.componentGo || !m.componentTransform ||
			!m.behaviourSetEnabled || !m.lightGetType || !m.lightGetColor || !m.lightSetColor ||
			!m.lightSetIntensity || !m.lightSetRange || !m.lightSetSpotAngle ||
			!m.transformGetPosition || !m.transformSetPosition || !m.transformGetEuler ||
			!m.transformSetRotation || !m.transformGetParent)
		{
			Log("[LTM] light methods incomplete findAll=%p setPos=%p setRot=%p",
				m.findAll, m.transformSetPosition, m.transformSetRotation);
			return false;
		}
		// il2cpp_type_get_object 在本作里返回原生元数据指针（非法 Type），
		// 必须改用 System.Type.GetType("全名, 程序集") 获得真正的托管 Type。
		const auto managedType = [&](const char* qualified, void* fallback) -> void* {
			if (!m.typeGetType || !g_api.stringNew) return fallback;
			void* text = g_api.stringNew(qualified);
			if (!text) return fallback;
			bool throwOnError = false;
			void* args[]{ text, &throwOnError };
			const Invocation result = InvokeEx(nullptr, m.typeGetType, args);
			void* type = (result.ok && result.value) ? result.value : nullptr;
			Log("[LTM] managed type '%s' -> %p (fallback %p)", qualified, type, fallback);
			return type ? type : fallback;
		};
		g_api.lightTypeObject = managedType("UnityEngine.Light, UnityEngine.CoreModule", typeObject(classType(g_api.lightClass)));
		if (g_api.gameObjectClass) g_api.gameObjectTypeObject = managedType("UnityEngine.GameObject, UnityEngine.CoreModule", typeObject(classType(g_api.gameObjectClass)));
		if (!g_api.lightTypeObject) return false;
		if (g_api.urpLightClass) g_api.urpLightTypeObject = managedType("UnityEngine.Rendering.Universal.UniversalAdditionalLightData, Unity.RenderPipelines.Universal.Runtime", typeObject(classType(g_api.urpLightClass)));
		if (g_api.cameraClass) g_api.cameraTypeObject = managedType("UnityEngine.Camera, UnityEngine.CoreModule", typeObject(classType(g_api.cameraClass)));
		g_api.volumeClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"Unity.RenderPipelines.Core.Runtime.dll", "UnityEngine.Rendering", "Volume");
		if (!g_api.volumeClass)
			g_api.volumeClass = FindClassInAnyImage(classFromName, assemblies, count, assemblyImage, "UnityEngine.Rendering", "Volume");
		if (g_api.volumeClass) g_api.volumeTypeObject = managedType("UnityEngine.Rendering.Volume, Unity.RenderPipelines.Core.Runtime", typeObject(classType(g_api.volumeClass)));
		g_api.shaderTypeObject = managedType("UnityEngine.Shader, UnityEngine.CoreModule", g_api.shaderClass ? typeObject(classType(g_api.shaderClass)) : nullptr);
		g_api.scriptableObjectClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "ScriptableObject");
		g_api.volumeProfileClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"Unity.RenderPipelines.Core.Runtime.dll", "UnityEngine.Rendering", "VolumeProfile");
		if (!g_api.volumeProfileClass)
			g_api.volumeProfileClass = FindClassInAnyImage(classFromName, assemblies, count, assemblyImage, "UnityEngine.Rendering", "VolumeProfile");
		if (g_api.volumeProfileClass)
			g_api.volumeProfileTypeObject = managedType("UnityEngine.Rendering.VolumeProfile, Unity.RenderPipelines.Core.Runtime", typeObject(classType(g_api.volumeProfileClass)));
		g_api.urpCameraDataClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"Unity.RenderPipelines.Universal.Runtime.dll", "UnityEngine.Rendering.Universal", "UniversalAdditionalCameraData");
		if (!g_api.urpCameraDataClass)
			g_api.urpCameraDataClass = FindClassInAnyImage(classFromName, assemblies, count, assemblyImage, "UnityEngine.Rendering.Universal", "UniversalAdditionalCameraData");
		if (g_api.urpCameraDataClass)
			g_api.urpCameraDataTypeObject = managedType("UnityEngine.Rendering.Universal.UniversalAdditionalCameraData, Unity.RenderPipelines.Universal.Runtime", typeObject(classType(g_api.urpCameraDataClass)));
		Log("[LTM] actor volume deps scriptable=%p profile=%p profileType=%p camData=%p camDataType=%p",
			g_api.scriptableObjectClass, g_api.volumeProfileClass, g_api.volumeProfileTypeObject,
			g_api.urpCameraDataClass, g_api.urpCameraDataTypeObject);
		g_api.actorLightClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"Unity.RenderPipelines.Universal.Runtime.dll", "VL.Rendering", "VLActorParameter");
		if (!g_api.actorLightClass)
			g_api.actorLightClass = FindClassInAnyImage(classFromName, assemblies, count, assemblyImage, "VL.Rendering", "VLActorParameter");
		// 必须在 actorLightClass 解析完成后再创建 Type 对象。
		if (g_api.actorLightClass) g_api.actorLightTypeObject = managedType("VL.Rendering.VLActorParameter, Unity.RenderPipelines.Universal.Runtime", typeObject(classType(g_api.actorLightClass)));
		Log("[LTM] actor class lookup volume=%p actor=%p actorType=%p",
			g_api.volumeClass, g_api.actorLightClass, g_api.actorLightTypeObject);
		g_api.shaderClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Shader");
		g_api.materialClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Material");
		g_api.rendererClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Renderer");
		if (g_api.rendererClass) g_api.rendererTypeObject = managedType("UnityEngine.Renderer, UnityEngine.CoreModule", typeObject(classType(g_api.rendererClass)));
		g_api.meshClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Mesh");
		g_api.meshFilterClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "MeshFilter");
		g_api.meshRendererClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "MeshRenderer");
		g_api.texture2DClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Texture2D");
		g_api.vector3Class = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Vector3");
		g_api.vector2Class = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Vector2");
		g_api.colorClass = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "Color");
		if (g_api.meshFilterClass) g_api.meshFilterTypeObject = managedType("UnityEngine.MeshFilter, UnityEngine.CoreModule", typeObject(classType(g_api.meshFilterClass)));
		if (g_api.meshRendererClass) g_api.meshRendererTypeObject = managedType("UnityEngine.MeshRenderer, UnityEngine.CoreModule", typeObject(classType(g_api.meshRendererClass)));
		if (g_api.texture2DClass) g_api.texture2DTypeObject = managedType("UnityEngine.Texture2D, UnityEngine.CoreModule", typeObject(classType(g_api.texture2DClass)));
		g_api.int32Class = FindClassInAnyImage(classFromName, assemblies, count, assemblyImage, "System", "Int32");
		m.materialSetShader = Method(g_api.materialClass, "set_shader", 1);
		m.materialSetTexture = Method(g_api.materialClass, "SetTexture", 2);
		m.materialSetMainTexture = Method(g_api.materialClass, "set_mainTexture", 1);
		if (g_api.meshClass)
		{
			m.meshSetVertices = Method(g_api.meshClass, "set_vertices", 1);
			m.meshSetColors = Method(g_api.meshClass, "set_colors", 1);
			m.meshSetTriangles = Method(g_api.meshClass, "set_triangles", 1);
			m.meshSetUV = Method(g_api.meshClass, "set_uv", 1);
		}
		if (g_api.meshFilterClass) m.meshFilterSetSharedMesh = Method(g_api.meshFilterClass, "set_sharedMesh", 1);
		if (g_api.texture2DClass)
		{
			m.textureCtor = Method(g_api.texture2DClass, ".ctor", 2);
			m.textureSetPixels = Method(g_api.texture2DClass, "SetPixels", 1);
			m.textureApply = Method(g_api.texture2DClass, "Apply", 0);
		}
		Log("[LTM] beam mesh deps mesh=%p filter=%p renderer=%p tex=%p v3=%p color=%p arrayNew=%p",
			g_api.meshClass, g_api.meshFilterClass, g_api.meshRendererClass, g_api.texture2DClass,
			g_api.vector3Class, g_api.colorClass, g_api.arrayNew);
		m.createPrimitive = Method(g_api.gameObjectClass, "CreatePrimitive", 1);
		m.transformSetLocalScale = Method(g_api.transformClass, "set_localScale", 1);
		m.objectSetName = Method(g_api.objectClass, "set_name", 1);
		m.setActive = Method(g_api.gameObjectClass, "SetActive", 1);
		if (void* renderSettings = FindClassInImages(classFromName, assemblies, count, assemblyImage, imageName,
			"UnityEngine.CoreModule.dll", "UnityEngine", "RenderSettings"))
		{
			g_api.ambientGetIntensity = Method(renderSettings, "get_ambientIntensity", 0);
			g_api.ambientSetIntensity = Method(renderSettings, "set_ambientIntensity", 1);
		}
		if (g_api.rendererClass) m.rendererSetSharedMaterial = Method(g_api.rendererClass, "set_sharedMaterial", 1);
		if (g_api.rendererClass) m.rendererSetEnabled = Method(g_api.rendererClass, "set_enabled", 1);
		if (g_api.shaderClass) m.shaderFind = Method(g_api.shaderClass, "Find", 1);
		if (g_api.materialClass)
		{
			m.materialCtor = Method(g_api.materialClass, ".ctor", 1);
			m.materialSetColor = Method(g_api.materialClass, "SetColor", 2);
		}
		if (g_api.gchandleNew)
		{
			void* types[]{ g_api.lightTypeObject, g_api.gameObjectTypeObject, g_api.urpLightTypeObject,
				g_api.cameraTypeObject, g_api.volumeTypeObject, g_api.rendererTypeObject, g_api.actorLightTypeObject };
			for (void* type : types)
				if (type && reinterpret_cast<uintptr_t>(type) >= 0x100000000ull)
					g_api.gchandleNew(type, false); // 永久持根
		}
		g_api.ready = true;
		Log("[LTM] api ready scene=%p/%p light=%p find=%p create=%d urp=%d volume=%p actor=%p reflect=%d", m.sceneGetActive, m.sceneGetRoots, g_api.lightClass, m.findAll,
			(g_api.objectNew && g_api.stringNew && m.goCtor && m.addComponent) ? 1 : 0,
			g_api.urpLightClass ? 1 : 0, g_api.volumeClass, g_api.actorLightClass,
			(g_api.findField && g_api.fieldGetValue && g_api.fieldSetValue && g_api.objectClassOf) ? 1 : 0);
		return true;
	}

	// ----------------------------------------------------------------- model
	struct LightInfo
	{
		int id = 0;
		std::string name;
		std::string path;
		int type = 0;
		bool enabled = true;
		bool active = true;
		float intensity = 0;
		float range = 0;
		float angle = 0;
		Color color;
		Vec3 position;
		Vec3 euler;
		void* component = nullptr;
		void* transform = nullptr;
		uint32_t componentHandle = 0;
		uint32_t transformHandle = 0;
		// 合成光柱（无模板场景用圆柱体+半透明材质模拟体积光）
		bool beamSynthetic = false;
		void* beamObject = nullptr;
		void* beamRenderer = nullptr;
		void* beamMaterial = nullptr;
		uint32_t beamHandle = 0;
		uint32_t beamRendererHandle = 0;
		uint32_t beamMaterialHandle = 0;
		float beamRadius = 0.25f;
		float beamHalfLength = 1.0f;
		Quat beamBaseRotation;
		Vec3 beamBasePosition;
		int beamSceneHandle = 0;
		float beamPhase = 0.0f;
		Color lastBeamColor{};
		float lastBeamAlpha = -1.0f;
		Quat lastBeamRotation{};
		Vec3 lastBeamPosition{};
		uint64_t lastBeamUpdateTick = 0;
	};

	struct Key
	{
		double time = 0;
		bool enabled = true;
		Vec3 position;
		Vec3 rotation;
		Color color{ 1, 1, 1, 1 };
		float intensity = -1.0f; // < 0 表示该帧不改颜色/亮度，沿用轨道静态值
		bool hasPosition = true;
		bool hasRotation = true;
		float range = -1;
		float angle = -1;
	};

	struct Track
	{
		int id = 0;
		bool stageOwned = false;
		std::string name;
		std::string path;
		bool enabled = true;
		Color color;
		float intensity = 1;
		float range = 10;
		float angle = 45;
		std::vector<Key> keys;
		// 0=fill 1=key 2=rim(back) 3=top；解析轨道时缓存，避免每帧做小写/查找分配
		int actorRole = 0;
		bool resolved = false;
		// Why a track is (or is not) bound to a scene light. Surfaced in the panel so a
		// missing light is distinguishable from a pending create or an ambiguous name.
		std::string bindStatus = "pending";
		std::string bindNote;
		void* component = nullptr;
		void* transform = nullptr;
		uint32_t componentHandle = 0;
		uint32_t transformHandle = 0;
		bool beamSynthetic = false;
		void* beamObject = nullptr;
		void* beamRenderer = nullptr;
		void* beamMaterial = nullptr;
		float beamRadius = 0.25f;
		float beamHalfLength = 1.0f;
		Quat beamBaseRotation;
		Vec3 beamBasePosition;
		float beamPhase = 0.0f;
		Color lastBeamColor{};
		float lastBeamAlpha = -1.0f;
		Quat lastBeamRotation{};
		Vec3 lastBeamPosition{};
		bool lastBeamEnabled = true;
		int beamSceneHandle = 0;
	};

	struct CreateRequest
	{
		int templateId = 0;
		bool point = false;
		bool atCamera = false;
		Color color;
		float intensity = 2.5f;
		float range = 14.0f;
		float angle = 45.0f;
		Vec3 position;
		Quat rotation;
		std::string name;
		bool relative = false; // position 是相对模板灯的偏移
		std::string kind;      // "spot" / "point" / "beam"
		bool hasAim = false;
		Vec3 aim;              // 瞄准点（相对灯组中心）
	};

	struct MoveRequest
	{
		int id = 0;
		Vec3 position;
		bool hasRotation = false;
		Vec3 rotation;
	};

	struct Snapshot
	{
		bool valid = false;
		bool enabled = true;
		Color color;
		float intensity = 0;
		float range = 0;
		float angle = 0;
		Vec3 position;
		Quat rotation;
	};

	struct AppliedStatic
	{
		bool valid = false;
		bool enabled = true;
		Color color;
		float intensity = 0;
		float range = 0;
		float angle = 0;
	};

	struct AppliedPose
	{
		bool valid = false;
		Vec3 position;
		Quat rotation;
		bool enabled = true;
		Color color;
		float intensity = 0.0f;
		bool hasColor = false;
		bool hasPosition = true;
		bool hasRotation = true;
		float range = -1;
		float angle = -1;
	};

	struct CameraInfo
	{
		bool found = false;
		Vec3 position;
		Vec3 euler;
		float fov = 60.0f;
	};

	struct Transport
	{
		bool available = false;
		bool playing = false;
		bool nativeClock = false;
		bool stageClock = false;
		std::string state = "unavailable";
		double time = 0;
		double duration = 0;
		double speed = 1;
	};

	struct RetiredLightHandles
	{
		void* component = nullptr;
		void* transform = nullptr;
		uint32_t componentHandle = 0;
		uint32_t transformHandle = 0;
		int releaseAfterTick = 0;
	};

	std::mutex g_mutex;
	std::vector<LightInfo> g_lights;
	std::vector<Track> g_tracks;
	std::map<int, Snapshot> g_snapshots;
	std::map<int, AppliedStatic> g_appliedStatic;
	std::map<int, AppliedPose> g_appliedPose;
	std::set<int> g_createdIds;
	std::vector<CreateRequest> g_createQueue;
	std::vector<MoveRequest> g_moveQueue;
	std::vector<int> g_deleteQueue;
	std::vector<int> g_disableQueue; // 切换预设时，不再使用但保留的自建灯：只关灯不销毁
	std::vector<RetiredLightHandles> g_retiredLightHandles; // Destroy 延迟完成前继续持有托管根
	int g_createSerial = 0;
	Transport g_transport;
	CameraInfo g_camera;
	std::chrono::steady_clock::time_point g_lastCameraRefresh{};
	std::atomic<bool> g_markersEnabled{ false };
	std::atomic<bool> g_markersClearRequest{ false };
	std::map<int, void*> g_markers;
	std::map<int, uint32_t> g_markerHandles;
	std::map<int, void*> g_markerTargets;
	std::atomic<bool> g_actorEnabledRequest{ false };
	std::atomic<float> g_actorAdditiveRequest{ 1.0f };
	std::atomic<float> g_actorStyleStrength{ 1.0f }; // 人物 toon 打光覆盖强度 0..2
	std::atomic<float> g_actorRimPowerRequest{ 3.0f }; // 轮廓光锐度
	std::atomic<float> g_actorColorR{ -1.0f };         // 人物主光颜色覆盖（<0 = 自动）
	std::atomic<float> g_actorColorG{ -1.0f };
	std::atomic<float> g_actorColorB{ -1.0f };
	std::atomic<bool> g_actorRestoreRequest{ false };
	std::atomic<bool> g_actorResolveRequest{ false };
	std::atomic<int> g_actorNativeCount{ 0 };          // 当前场景找到的原生 VLActorParameter 数量
	std::atomic<float> g_actorAdaptiveFactor{ 1.0f };  // 环境自适应附加光倍率
	std::atomic<int> g_scanPhase{ 0 };       // 扫描阶段标记，供 VEH 崩溃日志使用
	std::atomic<void*> g_scanMarker{ nullptr }; // 当前处理对象指针
	std::atomic<DWORD> g_unityThreadId{ 0 }; // 首次 Tick/RenderFrame 记录，用于线程守卫
	std::atomic<bool> g_keyboardEnabled{ false };
	std::atomic<int> g_selectedTrackId{ 0 };
	std::atomic<int> g_keyboardRevision{ 0 };
	std::atomic<ULONGLONG> g_flashUntil{ 0 };
	std::atomic<float> g_flashIntensity{ 6.0f };
	std::atomic<float> g_gain{ 10.0f };
	std::map<int, Vec3> g_rigOffsets;
	Vec3 g_rigCenter;
	std::atomic<float> g_rigDistance{ 6.0f };
	std::atomic<float> g_actorX{ 0.0f }, g_actorY{ 0.0f }, g_actorZ{ 0.0f };
	std::atomic<void*> g_actorPointer{ nullptr };
	GakuAutoToolsRegistryV1 g_autotoolsRegistry{};
	bool g_autotoolsRegistered = false;
	std::atomic<bool> g_sceneOverride{ false };
	std::atomic<bool> g_cleanLightMode{ false }; // true=不克隆舞台灯（干净自建灯）
	std::atomic<bool> g_beamsAllowed{ false };   // clean 模式下是否允许克隆光柱（默认关闭防止过曝）
	std::atomic<int> g_actorLayer{ -1 };          // 角色渲染层，用于让合成光柱与角色同层渲染
	std::atomic<float> g_beamWidthScale{ 0.35f }; // 光柱粗细倍率（面板可调）
	std::atomic<float> g_beamAlphaScale{ 0.85f }; // 光柱透明度倍率（面板可调）
	std::atomic<float> g_beamBpm{ 128.0f };       // 光柱节拍 BPM（做音乐联动）
	std::atomic<float> g_beamBeatOffset{ 0.0f };  // 节拍相位偏移（秒）
	std::atomic<int> g_beamTickCounter{ 0 };
	std::atomic<double> g_beamUpdateMsTotal{ 0.0 };
	std::atomic<int> g_beamUpdateCount{ 0 };
	std::atomic<int> g_renderFrameCount{ 0 };
	Stage2::Clock webClock;
	
	std::atomic<bool> g_sceneDumpRequested{ false };
	std::atomic<ULONGLONG> g_lastSceneChangeTick{ 0 };
	std::string g_sceneDumpKeyword;              // 只 dump 名字含该关键词的对象（空=默认列表）
	std::string g_beamTemplateName;              // 优先克隆的场景光柱模板名（空=自动搜索）
	std::unordered_set<int> g_beamIds;           // 合成光柱的灯 id（不参与普通灯属性写入）
	std::atomic<int> g_sceneOverrideRequest{ -1 };
	std::atomic<int> g_ambientDimRequest{ -1 };       // 面板线程只写请求，主线程执行
	std::atomic<float> g_rigRecenterRequest{ -1.0f }; // <0 表示无请求
	std::string g_lastCreateVerify = "none";          // 最近一次建灯回读结果
	std::atomic<int> g_rigRecenterMode{ 0 };          // 0 auto / 1 camera / 2 actor
	std::vector<CreateRequest> g_deferredCreates;
	std::vector<Track> g_retiredTracks; // 面板线程替换下来的旧轨道，主线程统一释放句柄
	std::atomic<bool> g_ambientDim{ false };
	float g_savedAmbient = -1.0f;
	std::atomic<float> g_ambientLevel{ 0.15f };
	std::unordered_set<int> g_sceneDimmed;
	bool IsCreatedLight(int id);
	int SetSceneLightsEnabledLocked(bool enabled, bool trackedOnly = false);
	void ApplyAmbientDimLocked(bool enabled);
	std::atomic<ULONGLONG> g_actorPoseStamp{ 0 };
	bool g_actorEntryRegistered = false;
	GakuActorEntryService g_actorEntryService{};
	void ActorPoseCallback(void* /*userData*/, void* actor);
	bool ReadActorCenterOnce(Vec3& center);
	void RestoreMmdMaterials();
	void MaintainMmdMaterials();
	void ApplyMmdMaterials();
	bool IsAlive(void* object);
	// ------------------------------------------------ actor multi（Live 多人打光）
	// actor-entry 服务对每个存活的 CampusActorController 各回调一次（见 GakuPlugin.h），
	// 因此不必枚举场景就能知道本帧有哪些角色。回调只登记指针/时间戳，
	// 位姿解析与灯组维护统一放在 Unity 主线程（Tick / RenderFrame）。
	void MaintainActorMulti();
	bool ActorSuspendedBySceneChange();
	void ResetActorMultiOnSceneChange();
	void DisableActorMultiOnResetLocked();
	bool ResolveActorCenter(void* actor, Vec3& center, void*& rootTransform, bool& fromRenderer);
	bool g_safeMode = false;
	constexpr int kHardMaxCreatedLights = 32;   // 自建灯绝对硬上限（防止无限建灯）
	constexpr int kDefaultLightLimit = 24;      // 默认软上限（面板可调，4~32）
	std::atomic<int> g_lightLimit{ kDefaultLightLimit };
	constexpr float kMaxWrittenIntensity = 80.0f;
	constexpr float kMaxBeamIntensity = 6.0f;    // 光柱单独限幅：体积光很容易过曝 // 防止 gain 放大后单灯强度过高导致画面过曝
	constexpr bool kActorLightingEnabled = true; // v0.9.18：人物附加光开放（预设/工具可开）
	// 场景遍历式“原生参数发现”在场景加载/切换期间调用 Unity GetComponent 会导致崩溃，默认关闭；
	// 仅保留安全的「类默认值读取」（CaptureParameterDefaults）。
	constexpr bool kNativeActorDiscoveryEnabled = false;
	// v0.9.87：是否覆盖游戏原生 toon 参数（颜色/轮廓）。
	// 主光/轮廓“角度”（extra 4/5/6）默认不覆盖——角度一旦被我们改写，头发各发束的
	// 明暗分区会跟原生不一致，出现发束间的生硬过渡。
	constexpr bool kActorToonExtrasEnabled = true;
	constexpr bool kActorAngleOverrideEnabled = false;
	// 只写 shadeColorAdditive（index 2）：附加光可见，且不改变主光方向/基色，
	// 头发发束仍按原生方式着色。bit0 lightColor / bit1 shadeColorMultiply /
	// bit2 shadeColorAdditive / bit3 rimColor。
	// 只覆盖 shadeColorMultiply（位 1）：轻微提亮阴影、保留阴影内部渐变，
	// 不再平铺加色（平铺会把脸/衣服刷白并放大 toon 硬边）。
	constexpr unsigned kActorToonWriteMask = (1u << 1);
	constexpr bool kCreateLightEnabled = true;    // v0.5.0：改用 Instantiate 复制已有灯
	std::mutex g_actorInfoMutex;
	bool g_actorInfoFound = false;
	std::string g_actorInfoStatus = "未启用";
	bool g_follow = false;
	double g_previewTime = 0;
	bool g_previewValid = false;
	bool g_hasTransportSample = false;
	int g_scanRevision = 0;
	int g_trackRevision = 0;
	int g_tickCount = 0;

	std::atomic<bool> g_scanRequested{ false };
	std::atomic<bool> g_fullReset{ false };
	std::atomic<bool> g_followFlag{ false };
	std::atomic<bool> g_restorePose{ false };
	std::atomic<bool> g_panelVisible{ false };
	std::atomic<bool> g_renderFrameActive{ false };
	const GakuRenderFrameStatusService* g_renderFrameStatus = nullptr;
	std::chrono::steady_clock::time_point g_lastRenderAttempt{};
	int g_renderFrameAttempts = 0;

	const GakuHostApi* g_host = nullptr;
	std::wstring g_assetsDir;
	std::wstring g_dataDir;
	std::wstring g_presetDir;
	const wchar_t* kEntry = L"index.html";
	const wchar_t* kHost = L"gakultm.local";
	GakuWebPanelEventSink g_sink = nullptr;
	void* g_sinkUser = nullptr;
	GakuWebPanelServiceV1 g_motionPanel{};
	std::atomic<bool> g_motionReady{ false };
	std::chrono::steady_clock::time_point g_lastTransportPoll{};
	std::chrono::steady_clock::time_point g_lastMotionServiceRefresh{};
	ULONGLONG g_lastMotionFailureLog = 0;
	std::chrono::steady_clock::time_point g_lastScan{};
	std::chrono::steady_clock::time_point g_scanNotBefore{};
	// 场景切换检测：旧场景的灯/轨道引用必须立即作废，否则写入已销毁对象会让 GC 崩溃。
	int g_lastActiveSceneHandle = 0;
	bool g_hasActiveSceneHandle = false;
	bool g_pendingAutoRescan = false;
	std::chrono::steady_clock::time_point g_autoRescanAt{};

	// ----------------------------------------------------------------- scan
	bool IsAlive(void* object);
	uint32_t RootHandle(void* object);
	void UnrootHandle(uint32_t& handle);

	// 扫描专用：getter 走直调。历史验证过该路径可用；配合 ScopedRoot 钉住数组/对象。
	template <typename T>
	T ScanGetter(void* method, void* target)
	{
		using Fn = T (*)(void*);
		return reinterpret_cast<Fn>(*reinterpret_cast<void**>(method))(target);
	}
	int ScanInt(void* method, void* target, int fallback = 0) { return method ? ScanGetter<int>(method, target) : fallback; }
	float ScanFloat(void* method, void* target, float fallback = 0.0f) { return method ? ScanGetter<float>(method, target) : fallback; }
	bool ScanBool(void* method, void* target, bool fallback = false) { return method ? ScanGetter<bool>(method, target) : fallback; }
	Vec3 ScanVec3(void* method, void* target) { return method ? ScanGetter<Vec3>(method, target) : Vec3{}; }
	Color ScanColor(void* method, void* target) { return method ? ScanGetter<Color>(method, target) : Color{}; }
	void* ScanTransform(void* go)
	{
		if (!go || !g_api.methods.gameObjectGetTransform) return nullptr;
		return ScanGetter<void*>(g_api.methods.gameObjectGetTransform, go);
	}
	std::string ScanName(void* object)
	{
		if (!object || !g_api.methods.getName) return {};
		void* string = ScanGetter<void*>(g_api.methods.getName, object);
		if (!string) return {};
		const int length = *reinterpret_cast<int*>(static_cast<char*>(string) + 0x10);
		const wchar_t* chars = reinterpret_cast<const wchar_t*>(static_cast<char*>(string) + 0x14);
		if (length <= 0 || !chars) return {};
		const int bytes = WideCharToMultiByte(CP_UTF8, 0, chars, length, nullptr, 0, nullptr, nullptr);
		if (bytes <= 0) return {};
		std::string out(static_cast<size_t>(bytes), '\0');
		WideCharToMultiByte(CP_UTF8, 0, chars, length, out.data(), bytes, nullptr, nullptr);
		return out;
	}

	// 只有真正的托管堆对象才允许 gchandle_new；il2cpp_type_get_object 在部分类型上
	// 会返回原生元数据指针（低地址），对这类指针建 GCHandle 会让 GC 崩溃。
	inline bool LooksLikeManagedHeap(void* object)
	{
		return object && reinterpret_cast<uintptr_t>(object) >= 0x100000000ull;
	}

	// GetComponent(Type) 使用直调：该游戏里 runtime_invoke 处理带 Type 参数的实例方法不可靠
	// （曾把元数据指针当 Type 传入导致 GameAssembly+0x94099B 崩溃）。GakuSRM 同样用直调。
	void* GetComponentDirect(void* go, void* type)
	{
		if (!go || !type || !g_api.methods.getComponent) return nullptr;
		using Fn = void* (*)(void*, void*);
		return reinterpret_cast<Fn>(*reinterpret_cast<void**>(g_api.methods.getComponent))(go, type);
	}

	// 枚举托管数组/对象期间必须用 GCHandle 钉住：
	// 迭代中任何 runtime_invoke 都可能触发 GC，未钉住的数组/包装器会被回收，
	// 之后再读数组数据（偏移 +0x20）即为历史 GameAssembly+0x94099B 类访问冲突。
	struct ScopedRoot
	{
		uint32_t handle = 0;
		ScopedRoot() = default;
		explicit ScopedRoot(void* object) { Keep(object); }
		void Keep(void* object)
		{
			if (handle && g_api.gchandleFree) g_api.gchandleFree(handle);
			handle = (g_api.gchandleNew && LooksLikeManagedHeap(object)) ? g_api.gchandleNew(object, false) : 0;
		}
		~ScopedRoot() { if (handle && g_api.gchandleFree) g_api.gchandleFree(handle); }
		ScopedRoot(const ScopedRoot&) = delete;
		ScopedRoot& operator=(const ScopedRoot&) = delete;
		ScopedRoot(ScopedRoot&& other) noexcept : handle(other.handle) { other.handle = 0; }
		ScopedRoot& operator=(ScopedRoot&& other) noexcept
		{
			if (this != &other)
			{
				if (handle && g_api.gchandleFree) g_api.gchandleFree(handle);
				handle = other.handle;
				other.handle = 0;
			}
			return *this;
		}
	};

	// 手动遍历活动场景的所有 GameObject（不使用 FindObjectsOfType）。
	std::vector<void*> CollectSceneGameObjects(size_t maxObjects)
	{
		std::vector<void*> objects;
		Methods& m = g_api.methods;
		if (!m.gameObjectGetTransform) return objects;
		void* sceneBox = nullptr;
		const char* source = "none";
		if (m.sceneGetActive)
		{
			const Invocation scene = InvokeEx(nullptr, m.sceneGetActive, nullptr);
			if (scene.ok && scene.value) { sceneBox = scene.value; source = "manager"; }
		}
		const auto sceneFromComponent = [&](void* component) -> void* {
			if (!component || !m.componentGo || !m.gameObjectGetScene) return nullptr;
			void* go = InvokeEx(component, m.componentGo, nullptr).value;
			if (!go) return nullptr;
			const Invocation boxed = InvokeEx(go, m.gameObjectGetScene, nullptr);
			return (boxed.ok && boxed.value) ? boxed.value : nullptr;
		};
		if (!sceneBox && m.cameraMain)
		{
			void* camera = InvokeEx(nullptr, m.cameraMain, nullptr).value;
			if (camera && IsAlive(camera)) { sceneBox = sceneFromComponent(camera); if (sceneBox) source = "camera.main"; }
		}
		if (!sceneBox && m.cameraAllCameras)
		{
			void* cameras = InvokeEx(nullptr, m.cameraAllCameras, nullptr).value;
			ScopedRoot camerasRoot(cameras);
			if (cameras)
			{
				const uintptr_t cameraCount = g_api.arrayLength(cameras);
				void** items = reinterpret_cast<void**>(static_cast<char*>(cameras) + 0x20);
				for (uintptr_t i = 0; i < cameraCount && i < 8; ++i)
				{
					void* camera = items[i];
					if (!camera || !IsAlive(camera)) continue;
					sceneBox = sceneFromComponent(camera);
					if (sceneBox) { source = "camera.all"; break; }
				}
			}
		}
		if (!sceneBox)
		{
			for (const LightInfo& light : g_lights)
			{
				if (!light.component || !IsAlive(light.component)) continue;
				sceneBox = sceneFromComponent(light.component);
				if (sceneBox) { source = "light"; break; }
			}
		}
		if (!sceneBox)
		{
			Log("[LTM] hierarchy: no scene camMain=%p cams=%p getScene=%p lights=%zu",
				(void*)m.cameraMain, (void*)m.cameraAllCameras, (void*)m.gameObjectGetScene, g_lights.size());
			return objects;
		}
		void* sceneClassPtr = g_api.sceneClass ? g_api.sceneClass : g_api.objectClassOf(sceneBox);
		void* getRoots = m.sceneGetRoots ? m.sceneGetRoots : Method(sceneClassPtr, "GetRootGameObjects", 0);
		if (!getRoots) { Log("[LTM] hierarchy: no GetRootGameObjects"); return objects; }
		void* sceneThis = (g_api.unbox) ? g_api.unbox(sceneBox) : sceneBox;
		if (!sceneThis) return objects;
		void* roots = InvokeEx(sceneThis, getRoots, nullptr).value;
		ScopedRoot rootsRoot(roots);
		Log("[LTM] hierarchy source=%s", source);
		if (!roots) return objects;
		const uintptr_t rootCount = g_api.arrayLength(roots);
		Log("[LTM] hierarchy roots=%zu", static_cast<size_t>(rootCount));
		if (rootCount == 0 || rootCount > 64) return objects;
		void** rootItems = reinterpret_cast<void**>(static_cast<char*>(roots) + 0x20);
		std::vector<void*> queue;
		std::vector<ScopedRoot> queueRoots;
		queue.reserve(maxObjects < 4096 ? maxObjects : 4096);
		queueRoots.reserve(maxObjects < 4096 ? maxObjects : 4096);
		for (uintptr_t i = 0; i < rootCount; ++i)
			if (rootItems[i]) { queue.push_back(rootItems[i]); queueRoots.emplace_back(rootItems[i]); }
		for (size_t index = 0; index < queue.size() && objects.size() < maxObjects; ++index)
		{
			void* go = queue[index];
			if (!go || !IsAlive(go)) continue;
			objects.push_back(go);
			void* transform = InvokeEx(go, m.gameObjectGetTransform, nullptr).value;
			if (!transform || !m.transformGetChildCount || !m.transformGetChild) continue;
			int childCount = 0;
			if (!ReadInt(m.transformGetChildCount, transform, childCount)) continue;
			for (int child = 0; child < childCount && child < 64; ++child)
			{
				void* childArgs[]{ &child };
				void* childTransform = InvokeEx(transform, m.transformGetChild, childArgs).value;
				if (!childTransform) continue;
				void* childGo = InvokeEx(childTransform, m.componentGo, nullptr).value;
				if (childGo) { queue.push_back(childGo); queueRoots.emplace_back(childGo); }
			}
		}
		Log("[LTM] hierarchy objects=%zu", objects.size());
		Log("[LTM] scan hierarchy objects done");
		return objects;
	}

	// 通过场景根节点手动遍历，避免 FindObjectsOfType（在 Live 场景会卡死进程）。
	std::vector<LightInfo> ScanLightsByHierarchy()
	{
		Log("[LTM] scan hierarchy begin");
		std::vector<LightInfo> lights;
		Methods& m = g_api.methods;
		if (!m.getComponent || !g_api.lightTypeObject) return lights;
		const std::vector<void*> objects = CollectSceneGameObjects(4000);
		for (void* go : objects)
		{
			void* light = GetComponentDirect(go, g_api.lightTypeObject);
			if (!light || !IsAlive(light)) continue;
			LightInfo info;
			info.component = light;
			info.id = GetInstanceId(light);
			info.name = GetName(light);
			info.transform = InvokeEx(light, m.componentTransform, nullptr).value;
			if (info.transform)
			{
				info.path = BuildPath(info.transform);
				ReadVec3(m.transformGetPosition, info.transform, info.position);
				ReadVec3(m.transformGetEuler, info.transform, info.euler);
			}
			ReadInt(m.lightGetType, light, info.type);
			TryReadBool(m.behaviourGetEnabled, light, info.enabled);
			ReadFloat(m.lightGetIntensity, light, info.intensity);
			ReadFloat(m.lightGetRange, light, info.range);
			ReadFloat(m.lightGetSpotAngle, light, info.angle);
			ReadColor(m.lightGetColor, light, info.color);
			lights.push_back(std::move(info));
			if (lights.size() >= 48) break;
		}
		return lights;
	}

	std::vector<LightInfo> ScanLights(const std::unordered_set<int>* ids = nullptr)
	{
		// 与 v0.8.2 保持一致的扫描实现：
		// 直接枚举 Light 组件 + 直调 getter，全程不建 GCHandle、不调用 GetComponent(Type)。
		// 直调不产生托管分配，因此数组在循环期间不会被 GC 回收。
		std::vector<LightInfo> lights;
		if (!g_api.ready) return lights;
		Methods& m = g_api.methods;
		if (!m.findAll || !g_api.lightTypeObject || !m.componentTransform) return lights;
		const bool includeInactive = ids != nullptr;
		using FindAllFn = void* (*)(void*, bool);
		void* array = reinterpret_cast<FindAllFn>(*reinterpret_cast<void**>(m.findAll))(
			g_api.lightTypeObject, includeInactive);
		if (!array) { Log("[LTM] scan array=null"); return lights; }
		const uintptr_t count = g_api.arrayLength(array);
		Log("[LTM] scan direct count=%zu", static_cast<size_t>(count));
		if (count == 0 || count > 16384) return lights;
		void** items = reinterpret_cast<void**>(static_cast<char*>(array) + 0x20);
		for (uintptr_t index = 0; index < count && (ids || lights.size() < 256); ++index)
		{
			void* light = items[index];
			if (!light) continue;
			LightInfo info;
			info.component = light;
			info.id = ScanInt(m.instanceId, light);
			if (!info.id || (ids && !ids->count(info.id))) continue;
			info.name = ScanName(light);
			info.transform = reinterpret_cast<void* (*)(void*)>(*reinterpret_cast<void**>(m.componentTransform))(light);
			if (!info.transform) continue;
			info.path = BuildPath(info.transform);
			info.type = ScanInt(m.lightGetType, light);
			info.enabled = ScanBool(m.behaviourGetEnabled, light, true);
			info.intensity = ScanFloat(m.lightGetIntensity, light);
			info.range = ScanFloat(m.lightGetRange, light);
			info.angle = ScanFloat(m.lightGetSpotAngle, light);
			info.color = ScanColor(m.lightGetColor, light);
			info.position = ScanVec3(m.transformGetPosition, info.transform);
			info.euler = ScanVec3(m.transformGetEuler, info.transform);
			lights.push_back(std::move(info));
		}
		Log("[LTM] scan lights=%zu", lights.size());
		return lights;
	}

	bool IsAlive(void* object)
	{
		if (!object) return false;
		if (!g_api.methods.aliveCheck) return true; // 无法检查时按存活处理，避免误释放托管根
		// op_Implicit 是静态托管运算符。通过 runtime_invoke 传参，避免直接函数指针调用时
		// 不同 IL2CPP 版本隐藏 MethodInfo 参数/ABI 不一致导致访问冲突。
		void* args[]{ object };
		const Invocation result = InvokeEx(nullptr, g_api.methods.aliveCheck, args);
		if (!result.ok || !result.value || !g_api.unbox) return true;
		const auto* value = static_cast<const unsigned char*>(g_api.unbox(result.value));
		return value ? (*value != 0) : true;
	}

	// 读取当前活动场景的 handle（Scene.get_handle），用于检测场景切换。
	// 注意：必须在主线程调用；每帧一次会有托管装箱分配，调用方做 250ms 限频。
	int ActiveSceneHandle()
	{
		Methods& m = g_api.methods;
		if (!m.sceneGetActive) return 0;
		const Invocation scene = InvokeEx(nullptr, m.sceneGetActive, nullptr);
		if (!scene.ok || !scene.value)
		{
			static bool loggedFailure = false;
			if (!loggedFailure)
			{
				loggedFailure = true;
				Log("[LTM] scene handle unavailable: getActive ok=%d value=%p", scene.ok ? 1 : 0, scene.value);
			}
			return 0;
		}
		// 装箱 Scene 结构体的数据区即 Scene 值（m_Handle 在第一个 int）。
		// 同时尝试用 unbox 后的值指针调用 get_handle（值类型实例方法必须传未装箱指针）。
		if (m.sceneGetHandle && g_api.unbox)
		{
			void* valuePtr = g_api.unbox(scene.value);
			if (valuePtr)
			{
				const Invocation handle = InvokeEx(valuePtr, m.sceneGetHandle, nullptr);
				if (handle.ok && handle.value)
				{
					const int* value = static_cast<const int*>(g_api.unbox(handle.value));
					if (value && *value != 0) return *value;
				}
			}
		}
		return *reinterpret_cast<const int*>(static_cast<const char*>(scene.value) + 0x10);
	}

	// 对“正在驱动/自建”的灯保留托管根句柄（有界：≤ 12 盏 × 2），
	// 防止场景切换后 Unity 包装对象被 GC 回收、后续 IsAlive/写入悬空崩溃。
	uint32_t RootHandle(void* object)
	{
		if (!g_api.gchandleNew || !LooksLikeManagedHeap(object)) return 0;
		return g_api.gchandleNew(object, false);
	}

	void UnrootHandle(uint32_t& handle)
	{
		if (handle && g_api.gchandleFree)
		{
			Log("[LTM] gchandle_free %u", handle);
			g_api.gchandleFree(handle);
			Log("[LTM] gchandle_free %u done", handle);
		}
		handle = 0;
	}



	void DestroyGameObject(void* go)
	{
		if (!go || !g_api.methods.destroyObject) return;
		if (!IsAlive(go)) return;
		// Object.Destroy 是静态托管方法，统一经 runtime_invoke 处理 IL2CPP ABI。
		void* args[]{ go };
		const Invocation result = InvokeEx(nullptr, g_api.methods.destroyObject, args);
		if (!result.ok) Log("[LTM] Object.Destroy invoke failed go=%p", go);
	}

	// 主线程刷新相机：只用 Camera.main（安全）；渲染回调可用时由 Camera.current 更新。
	// 不再用 FindObjectsOfType(Camera) 枚举——场景加载/切换中调用 Unity 枚举会导致崩溃。
	void RefreshCameraInfo()
	{
		const auto now = std::chrono::steady_clock::now();
		if (g_lastCameraRefresh.time_since_epoch().count() != 0 &&
			now - g_lastCameraRefresh < std::chrono::milliseconds(2000)) return;
		g_lastCameraRefresh = now;
		CameraInfo info;
		void* camera = nullptr;
		if (g_api.methods.cameraMain)
			camera = InvokeEx(nullptr, g_api.methods.cameraMain, nullptr).value;
		if (camera && IsAlive(camera) && g_api.methods.componentTransform)
		{
			if (void* transform = InvokeEx(camera, g_api.methods.componentTransform, nullptr).value)
			{
				if (ReadVec3(g_api.methods.transformGetPosition, transform, info.position) &&
					ReadVec3(g_api.methods.transformGetEuler, transform, info.euler))
				{
					if (g_api.methods.cameraGetFov) ReadFloat(g_api.methods.cameraGetFov, camera, info.fov);
					info.found = true;
				}
			}
		}
		std::lock_guard<std::mutex> lock(g_mutex);
		if (info.found)
		{
			const bool changed = !g_camera.found;
			g_camera = info;
			if (changed) Log("[LTM] camera found (main) pos=%.1f,%.1f,%.1f", info.position.x, info.position.y, info.position.z);
		}
		else if (g_camera.found && now - g_lastCameraRefresh > std::chrono::seconds(8))
		{
			// 相机长时间不可用才清空，避免场景切换期间丢失位姿
			g_camera = CameraInfo{};
		}
	}

	// 渲染回调里读 Camera.current（安全、无枚举），节流到每 5 帧一次。
	void UpdateCameraFromCurrentLocked()
	{
		static int counter = 0;
		if (++counter % 5 != 0) return;
		if (!g_api.methods.cameraGetCurrent) return;
		void* camera = InvokeEx(nullptr, g_api.methods.cameraGetCurrent, nullptr).value;
		if (!camera || !IsAlive(camera) || !g_api.methods.componentTransform) return;
		void* transform = InvokeEx(camera, g_api.methods.componentTransform, nullptr).value;
		if (!transform) return;
		CameraInfo info;
		if (!ReadVec3(g_api.methods.transformGetPosition, transform, info.position)) return;
		if (!ReadVec3(g_api.methods.transformGetEuler, transform, info.euler)) return;
		if (g_api.methods.cameraGetFov) ReadFloat(g_api.methods.cameraGetFov, camera, info.fov);
		info.found = true;
		g_camera = info;
	}

	// 灯组中心：mode=actor 只用人物；mode=camera 只用镜头；auto 先人物后镜头。
	// 镜头模式：优先镜头前方 distance 米，Live 相机在高处时投影到舞台平面（y≈2 m）。
	Vec3 RigCenter(float distance, const char* mode = "auto")
	{
		const std::string kind = mode ? mode : "auto";
		if (kind != "camera")
		{
			Vec3 actorCenter;
			if (ReadActorCenterOnce(actorCenter))
			{
				Log("[LTM] rig center source=actor pos=%.1f,%.1f,%.1f",
					actorCenter.x, actorCenter.y, actorCenter.z);
				return actorCenter;
			}
			Log("[LTM] rig center: actor unavailable, falling back to camera");
		}
		if (g_camera.found)
		{
			const Quat rotation = EulerToQuat(g_camera.euler);
			const Vec3 forward = RotateVector(rotation, Vec3{ 0, 0, 1 });
			Vec3 center{ g_camera.position.x + forward.x * distance,
				g_camera.position.y + forward.y * distance,
				g_camera.position.z + forward.z * distance };
			if (center.y > 7.5f)
			{
				const float targetY = 2.0f;
				if (forward.y < -0.02f)
				{
					const float t = (targetY - g_camera.position.y) / forward.y;
					if (t > 1.0f && t < 300.0f)
					{
						center.x = g_camera.position.x + forward.x * t;
						center.y = targetY;
						center.z = g_camera.position.z + forward.z * t;
					}
				}
				center.y = std::clamp(center.y, 0.5f, 7.5f);
			}
			Log("[LTM] rig center source=camera pos=%.1f,%.1f,%.1f", center.x, center.y, center.z);
			return center;
		}
		for (const LightInfo& light : g_lights)
			if (light.component && IsAlive(light.component)) return light.position;
		return Vec3{ 0, 4, -4 };
	}

	// 调用方必须已持有 g_mutex。
	bool CameraDefaultPose(Vec3& position, Quat& rotation)
	{
		if (!g_camera.found) return false;
		const Quat cameraRotation = EulerToQuat(g_camera.euler);
		const Vec3 forward = RotateVector(cameraRotation, Vec3{ 0, 0, 1 });
		position = Vec3{ g_camera.position.x + forward.x * 3.0f,
			g_camera.position.y + forward.y * 3.0f + 0.8f,
			g_camera.position.z + forward.z * 3.0f };
		rotation = cameraRotation;
		return true;
	}

	// --------------------------------------------------------- reflection
	void DestroyGameObject(void* go);

	struct FieldRef { void* field = nullptr; };

	bool FindFieldRef(void* object, const char* name, FieldRef& out)
	{
		out = {};
		if (!object || !g_api.objectClassOf || !g_api.findField) return false;
		void* klass = g_api.objectClassOf(object);
		for (int depth = 0; klass && depth < 16; ++depth)
		{
			void* field = g_api.findField(klass, name);
			if (field && !(g_api.fieldFlags && (g_api.fieldFlags(field) & 0x10)))
			{
				out.field = field;
				return true;
			}
			klass = g_api.classParent ? g_api.classParent(klass) : nullptr;
		}
		return false;
	}

	bool ReadField(void* object, const FieldRef& ref, void* buffer)
	{
		if (!ref.field || !g_api.fieldGetValue) return false;
		g_api.fieldGetValue(object, ref.field, buffer);
		return true;
	}

	bool WriteField(void* object, const FieldRef& ref, const void* buffer)
	{
		if (!ref.field || !g_api.fieldSetValue) return false;
		g_api.fieldSetValue(object, ref.field, const_cast<void*>(buffer));
		return true;
	}

	struct ParameterRef
	{
		void* object = nullptr;
		FieldRef value;
		FieldRef overrideState;
		bool valid = false;
	};

	bool ResolveParameter(void* component, const char* name, ParameterRef& out)
	{
		out = {};
		FieldRef field;
		if (!FindFieldRef(component, name, field)) return false;
		void* parameter = nullptr;
		if (!ReadField(component, field, &parameter) || !parameter) return false;
		out.object = parameter;
		if (!FindFieldRef(parameter, "m_Value", out.value)) return false;
		if (!FindFieldRef(parameter, "m_OverrideState", out.overrideState)) return false;
		out.valid = true;
		return true;
	}

	bool ParameterSetFloat(const ParameterRef& parameter, float value)
	{
		return parameter.valid && WriteField(parameter.object, parameter.value, &value);
	}

	bool ParameterSetOverride(const ParameterRef& parameter, bool value)
	{
		return parameter.valid && WriteField(parameter.object, parameter.overrideState, &value);
	}

	// ------------------------------------------------------ actor lighting v2
	// GakuMotion 方案：不修改游戏自带 Volume，而是新建
	// “高优先级全局 Volume + VolumeProfile + VLActorParameter”，
	// 放到相机 volumeLayerMask 的第一个层，priority=10000 压过游戏内所有 Volume。
	// 游戏自带的 VLActorParameter 参数集（不同部位可能各有一份；读默认值并同步写入）
	struct ActorParamSet
	{
		ParameterRef additive;
		bool additiveValid = false;
		float nativeAdditive = 1.0f;
		ParameterRef extra[7];
		bool extraValid[7]{};
		float nativeExtra[7][4]{};
	};

	struct ActorLightingRuntime
	{
		bool found = false;
		void* volumeObject = nullptr;    // 自建 Volume 的 GameObject（第一个）
		void* volumeComponent = nullptr; // Volume 组件
		std::vector<void*> volumeObjects; // 每层各一份（不同相机 volumeLayerMask 不同）
		ParameterRef additive;
		ParameterRef extra[7];
		bool extraValid[7]{};
		std::chrono::steady_clock::time_point nextResolve{};
		// v0.9.85：原生默认值基准 + 全参数集同步 + 环境自适应
		std::vector<ActorParamSet> nativeSets;
		bool nativeDiscovered = false;
		int nativeSceneHandle = 0;
		// 自建 VLActorParameter 创建时的类默认值（游戏 C# 字段初始值），作为基准兜底
		ActorParamSet classDefaults;
		bool classDefaultsCaptured = false;
		float adaptive = 1.0f;
		float adaptiveTarget = 1.0f;
		ULONGLONG adaptiveAt = 0;
		ULONGLONG adaptiveUpdateAt = 0;
	};

	ActorLightingRuntime g_actor;

	// ------------------------------------------------------ actor multi（Live）
	// 引擎事实：VLActorParameter 是 VolumeProfile 里的 VolumeParameter，全局唯一，
	// 同一相机内所有角色共用同一套值，所以「每个角色独立 toon 参数」在引擎层不可行
	// （自建 Volume 已经 priority=10000 压过游戏，再想按角色不同只能改材质，风险高且未验证）。
	// 这里做可验证的次优方案：全局 Volume 保持现状（共享），另外给每个识别到的角色
	// 各生成 1~2 盏真实 Unity 灯（Key/Rim），独立跟随该角色 —— 多偶像因此可以各自被照亮，
	// 灯的位置/强度/颜色互相独立，不再只有一个全局光包。
	constexpr int kMaxTrackedActors = 8;        // 最多跟踪 8 个角色（Live 偶像数）
	constexpr int kMaxActorRigs = 4;            // 最多给 4 个角色各配一套独立补光灯
	constexpr int kActorRigLightsPerActor = 2;  // 每个角色 2 盏：Key + Rim
	constexpr ULONGLONG kActorSeenTtlMs = 1500;          // 1.5s 未收到回调视为退场
	constexpr ULONGLONG kActorBoundsIntervalMs = 250;    // 包围盒中心轮转刷新间隔（多角色均分）
	constexpr ULONGLONG kActorRigQueueIntervalMs = 1200; // 建灯请求重试间隔

	std::atomic<bool> g_actorMultiEnabled{ false };      // 面板请求：多人独立补光
	std::atomic<bool> g_actorMultiResetRequest{ false }; // 关闭后由主线程收尾
	std::atomic<bool> g_actorMultiReacquire{ false };    // 场景切换挂起结束后重新识别角色
	std::atomic<int> g_actorCount{ 0 };                  // 当前识别到的角色数
	std::atomic<int> g_actorRiggedCount{ 0 };            // 已配上独立灯的角色数
	std::atomic<void*> g_actorSeen[kMaxTrackedActors];
	std::atomic<ULONGLONG> g_actorSeenTick[kMaxTrackedActors];
	std::atomic<int> g_actorSeenCount{ 0 };
	std::mutex g_actorMultiMutex;                        // 保护 status / id 快照（面板线程只读）
	// ------------------------------------------------- MMD 材质原型（实验）
	// 把角色渲染器材质临时换成 URP Simple Lit，让真实灯光能像 Blender 那样产生渐变/轮廓光。
	std::atomic<bool> g_mmdMaterialsRequested{ false };
	bool g_mmdExperimental = false;   // 面板/工具请求
	std::atomic<bool> g_mmdMaterialsOn{ false };          // 实际生效状态（主线程发布）
	struct MmdSwapEntry
	{
		void* renderer;
		void* original;
		void* replacement;
	};
	std::vector<MmdSwapEntry> g_mmdSwapped;
	int g_mmdSceneHandle = 0;

	std::string g_actorMultiStatus = "未启用";
	std::vector<int> g_actorIdSnapshot;
	std::vector<std::string> g_actorCharacterSnapshot;      // parallel to g_actorIdSnapshot
	std::unordered_map<std::string, std::string> g_actorNameByCode; // character code -> display name
	std::unordered_map<int, std::string> g_actorCharacterByInstance; // Unity InstanceID -> character code
	struct ActorRigSettings
	{
		bool enabled[2]{true, true};
		float intensity[2]{4.5f, 2.8f};
	};
	std::unordered_map<int, ActorRigSettings> g_actorRigSettings; // guarded by g_actorMultiMutex

	// Updated and read under g_mutex. Each sample covers one lamp's position and rotation.
	struct ActorRigPoseStats
	{
		uint64_t written = 0;
		uint64_t skipped = 0;
		uint64_t failed = 0;
	};
	ActorRigPoseStats g_actorRigPoseStats;

	struct ActorRigPoseCache
	{
		void* transform = nullptr;
		int lightId = 0;
		Vec3 position{};
		Vec3 target{};
		ULONGLONG writtenAt = 0;

		bool NeedsWrite(int id, void* currentTransform, const Vec3& nextPosition, const Vec3& nextTarget, ULONGLONG now) const
		{
			// Refresh periodically so an external editor cannot permanently move an actor light.
			return !transform || lightId != id || transform != currentTransform || now - writtenAt >= 1000 ||
				position.x != nextPosition.x || position.y != nextPosition.y || position.z != nextPosition.z ||
				target.x != nextTarget.x || target.y != nextTarget.y || target.z != nextTarget.z;
		}
	};

	struct ActorTrack
	{
		void* component = nullptr; // CampusActorController
		void* transform = nullptr; // 根 Transform（缓存；场景切换时整体丢弃）
		Vec3 boundsCenter{};       // Renderer 包围盒中心（身体位置）
		Vec3 rootPosition{};
		bool hasRootPosition = false;
		float yaw = 0.0f;          // 角色朝向（度），用于把 Key/Rim 放到角色前后
		std::string character;     // 角色代号（kcna…），取自 Unity 实例 ID 映射或本角色模型名
		int rootGoId = 0;          // 角色根 GameObject 的 InstanceID
		int componentId = 0;       // CampusActorController 的 InstanceID（GakuMotion 的 actorInstanceId 可能指它）
		ULONGLONG lastSeenTick = 0;
		ULONGLONG lastBoundsTick = 0;
		ULONGLONG lastQueueTick[kActorRigLightsPerActor]{ 0, 0 };
		bool rigEnabled[kActorRigLightsPerActor]{ true, true };
		float rigIntensity[kActorRigLightsPerActor]{ 4.5f, 2.8f };
		ActorRigPoseCache rigPose[kActorRigLightsPerActor]{};
		int id = 0;                // 显示用稳定 id（1..N）
		bool present = false;
	};
	void UpdateActorRigRoot(ActorTrack& track, const Vec3& position)
	{
		if (track.hasRootPosition && track.lastBoundsTick != 0)
		{
			track.boundsCenter.x += position.x - track.rootPosition.x;
			track.boundsCenter.y += position.y - track.rootPosition.y;
			track.boundsCenter.z += position.z - track.rootPosition.z;
		}
		track.rootPosition = position;
		track.hasRootPosition = true;
	}

	std::vector<ActorTrack> g_actors; // 只在 Unity 主线程读写
	int g_actorIdSerial = 0;

	// Model objects are named like mdl_chr_kcna-base-0000; the code after the prefix
	// identifies the idol without depending on load order.
	std::string CharacterCodeFromModelName(const std::string& name)
	{
		const size_t at = name.find("mdl_chr_");
		if (at == std::string::npos) return {};
		size_t begin = at + 8;
		size_t end = begin;
		while (end < name.size() && ((name[end] >= 'a' && name[end] <= 'z') || (name[end] >= '0' && name[end] <= '9'))) ++end;
		if (end - begin < 3 || end - begin > 8) return {};
		return name.substr(begin, end - begin);
	}

	// Reads the actor's own hierarchy. Bounded like ResolveActorCenter and never throws.
	std::string ReadActorCharacter(void* actor)
	{
		if (!actor || !g_api.methods.componentTransform) return {};
		void* root = InvokeEx(actor, g_api.methods.componentTransform, nullptr).value;
		if (!root) return {};
		std::vector<void*> queue{ root };
		for (size_t index = 0; index < queue.size() && index < 160; ++index)
		{
			void* transform = queue[index];
			if (!transform || !IsAlive(transform)) continue;
			if (g_api.methods.componentGo)
			{
				if (void* go = InvokeEx(transform, g_api.methods.componentGo, nullptr).value)
				{
					const std::string code = CharacterCodeFromModelName(GetName(go));
					if (!code.empty()) return code;
				}
			}
			if (g_api.methods.transformGetChildCount && g_api.methods.transformGetChild)
			{
				int count = 0;
				if (ReadInt(g_api.methods.transformGetChildCount, transform, count))
				{
					for (int child = 0; child < count && child < 12; ++child)
					{
						void* childArgs[]{ &child };
						if (void* childTransform = InvokeEx(transform, g_api.methods.transformGetChild, childArgs).value)
							queue.push_back(childTransform);
					}
				}
			}
		}
		return {};
	}

	bool BuildActorRigLightName(int actorId, int role, std::string& out)
	{
		if (actorId <= 0 || role < 0 || role >= kActorRigLightsPerActor) return false;
		char name[64]{};
		snprintf(name, sizeof(name), "GakuLTM Actor %02d %s", actorId, role == 0 ? "Key" : "Rim");
		out = name;
		return true;
	}

	// 角色 id -> 灯色：轻微色差让「每个偶像各有一盏自己的光」肉眼可辨。
	void ActorRigColor(int actorId, int role, Color& out)
	{
		static const Color keyPalette[4] = {
			Color{ 1.00f, 0.95f, 0.86f, 1.0f },
			Color{ 0.84f, 0.93f, 1.00f, 1.0f },
			Color{ 1.00f, 0.88f, 0.94f, 1.0f },
			Color{ 0.88f, 1.00f, 0.87f, 1.0f }
		};
		static const Color rimPalette[4] = {
			Color{ 0.72f, 0.82f, 1.00f, 1.0f },
			Color{ 1.00f, 0.82f, 0.68f, 1.0f },
			Color{ 0.86f, 0.76f, 1.00f, 1.0f },
			Color{ 0.76f, 1.00f, 0.92f, 1.0f }
		};
		const int index = ((actorId > 0 ? actorId : 1) - 1) & 3;
		out = role == 0 ? keyPalette[index] : rimPalette[index];
	}

	// 灯位预算：同时受面板软上限与自建灯硬上限约束（existing = 已建 + 待建）。
	int ActorRigLightBudget(int limit, int existing, int requested)
	{
		if (requested <= 0 || existing < 0) return 0;
		const int room = std::min(limit - existing, kHardMaxCreatedLights - existing);
		return room <= 0 ? 0 : std::min(requested, room);
	}

	Quat LookRotationTowards(const Vec3& position, const Vec3& target)
	{
		const Vec3 dir{ target.x - position.x, target.y - position.y, target.z - position.z };
		const float length = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
		if (length <= 1e-4f) return Quat{};
		const float pitch = -asinf(std::clamp(dir.y / length, -1.0f, 1.0f));
		const float yaw = atan2f(dir.x, dir.z);
		return EulerToQuat(Vec3{ pitch * kRad2Deg, yaw * kRad2Deg, 0.0f });
	}

	// 每个角色一套灯位：Key 在角色左前上方，Rim 在角色后上方，都瞄准身体中心。
	void ComputeActorRigPose(const ActorTrack& track, int role, Vec3& position, Vec3& target)
	{
		const Vec3 center = track.boundsCenter;
		const float yawRad = track.yaw * (kPi / 180.0);
		Vec3 forward{ std::sin(yawRad), 0.0f, std::cos(yawRad) };
		if (fabsf(forward.x) + fabsf(forward.z) < 1e-4f) forward = Vec3{ 0.0f, 0.0f, 1.0f };
		const Vec3 right{ forward.z, 0.0f, -forward.x };
		if (role == 0)
		{
			position = Vec3{ center.x + forward.x * 2.2f + right.x * 1.5f,
				center.y + 1.6f,
				center.z + forward.z * 2.2f + right.z * 1.5f };
		}
		else
		{
			position = Vec3{ center.x - forward.x * 2.0f - right.x * 0.6f,
				center.y + 2.0f,
				center.z - forward.z * 2.0f - right.z * 0.6f };
		}
		target = Vec3{ center.x, center.y + 0.15f, center.z };
	}

	CreateRequest MakeActorRigRequest(const ActorTrack& track, int role)
	{
		CreateRequest request;
		BuildActorRigLightName(track.id, role, request.name);
		request.point = false;
		request.atCamera = false;
		request.relative = false;
		request.kind = "spot";
		Color color;
		ActorRigColor(track.id, role, color);
		request.color = color;
		request.intensity = track.rigIntensity[role];
		request.range = role == 0 ? 8.0f : 7.0f;
		request.angle = role == 0 ? 55.0f : 45.0f;
		Vec3 position, target;
		ComputeActorRigPose(track, role, position, target);
		request.position = position;
		request.rotation = LookRotationTowards(position, target);
		request.hasAim = false;
		return request;
	}

	// ------------------------------ actor seen 表：回调写、主线程消费
	// 回调里绝不调 IL2CPP、不分配（与既有 ActorPoseCallback 约定一致）。
	void RegisterActorSeen(void* actor)
	{
		if (!actor) return;
		const ULONGLONG now = GetTickCount64();
		const int count = g_actorSeenCount.load(std::memory_order_relaxed);
		for (int index = 0; index < count; ++index)
		{
			if (g_actorSeen[index].load(std::memory_order_relaxed) != actor) continue;
			g_actorSeenTick[index].store(now, std::memory_order_relaxed);
			return;
		}
		if (count >= kMaxTrackedActors) return;
		g_actorSeen[count].store(actor, std::memory_order_relaxed);
		g_actorSeenTick[count].store(now, std::memory_order_relaxed);
		g_actorSeenCount.store(count + 1, std::memory_order_relaxed);
	}

	void ClearActorSeen()
	{
		for (int index = 0; index < kMaxTrackedActors; ++index)
		{
			g_actorSeen[index].store(nullptr, std::memory_order_relaxed);
			g_actorSeenTick[index].store(0, std::memory_order_relaxed);
		}
		g_actorSeenCount.store(0, std::memory_order_relaxed);
	}

	// 清掉超时角色（不做任何 Unity 调用）。返回剩余数量。
	int PruneActorSeen(ULONGLONG now, ULONGLONG ttl)
	{
		int count = g_actorSeenCount.load(std::memory_order_relaxed);
		for (int index = 0; index < count;)
		{
			const ULONGLONG seen = g_actorSeenTick[index].load(std::memory_order_relaxed);
			if (seen != 0 && now >= seen && now - seen <= ttl) { ++index; continue; }
			const int last = count - 1;
			if (index != last)
			{
				g_actorSeen[index].store(g_actorSeen[last].load(std::memory_order_relaxed), std::memory_order_relaxed);
				g_actorSeenTick[index].store(g_actorSeenTick[last].load(std::memory_order_relaxed), std::memory_order_relaxed);
			}
			g_actorSeen[last].store(nullptr, std::memory_order_relaxed);
			g_actorSeenTick[last].store(0, std::memory_order_relaxed);
			--count;
		}
		g_actorSeenCount.store(count, std::memory_order_relaxed);
		return count;
	}

	// 面板/state 读取的快照发布；只在内容变化时写日志。
	void PublishActorMultiStatus(const std::string& status, int count, int rigged)
	{
		static ULONGLONG lastRefresh = 0;
		const ULONGLONG now = GetTickCount64();
		bool changed = false;
		{
			std::lock_guard<std::mutex> lock(g_actorMultiMutex);
			const bool basicChanged = g_actorMultiStatus != status ||
				g_actorCount.load(std::memory_order_relaxed) != count ||
				g_actorRiggedCount.load(std::memory_order_relaxed) != rigged;
			// 每帧都重建 id 快照没有必要：无变化时最多每秒刷新一次，避免每帧分配。
			if (!basicChanged && now - lastRefresh < 1000) return;
			lastRefresh = now;
			std::vector<int> ids;
			ids.reserve(g_actors.size());
			for (const ActorTrack& track : g_actors) ids.push_back(track.id);
			changed = basicChanged || ids != g_actorIdSnapshot;
			g_actorMultiStatus = status;
			g_actorIdSnapshot.swap(ids);
			// Character codes ride along with the id snapshot so the panel thread never
			// touches g_actors (Unity main thread only).
			std::vector<std::string> codes;
			codes.reserve(g_actors.size());
			for (const ActorTrack& track : g_actors) codes.push_back(track.character);
			g_actorCharacterSnapshot.swap(codes);
			for (auto it = g_actorRigSettings.begin(); it != g_actorRigSettings.end(); )
			{
				if (std::find(g_actorIdSnapshot.begin(), g_actorIdSnapshot.end(), it->first) == g_actorIdSnapshot.end())
					it = g_actorRigSettings.erase(it);
				else ++it;
			}
		}
		g_actorCount.store(count, std::memory_order_relaxed);
		g_actorRiggedCount.store(rigged, std::memory_order_relaxed);
		if (changed)
			Log("[LTM] actor multi: status=%s actors=%d rigged=%d", status.c_str(), count, rigged);
	}

	// A disabled light reserved by a pending same-name request is not a free slot.
	bool IsUnreservedLightLocked(const LightInfo& light)
	{
		// Cheap rejection first: only a disabled plugin-owned lamp can enter the pool.
		if (light.enabled || !light.component || g_createdIds.count(light.id) == 0) return false;
		if (g_actorMultiEnabled.load(std::memory_order_relaxed))
		{
			// A rig lamp the user switched off still belongs to that actor; it is not a free slot.
			std::lock_guard<std::mutex> lock(g_actorMultiMutex);
			for (const auto& [id, settings] : g_actorRigSettings)
				for (int role = 0; role < kActorRigLightsPerActor; ++role)
				{
					std::string name;
					if (!settings.enabled[role] && BuildActorRigLightName(id, role, name) && name == light.name) return false;
				}
		}
		return std::none_of(g_createQueue.begin(), g_createQueue.end(), [&](const CreateRequest& request) {
				return request.name == light.name;
			}) && std::none_of(g_tracks.begin(), g_tracks.end(), [&](const Track& track) {
				return track.name == light.name || (track.resolved && track.id == light.id);
			});
	}

	// 调用方必须持有 g_mutex。
	bool FindActorRigLightLocked(const std::string& name, LightInfo& out)
	{
		for (const LightInfo& light : g_lights)
		{
			if (!g_createdIds.count(light.id)) continue;
			if (light.name != name) continue;
			out = light;
			return true;
		}
		return false;
	}

	// 角色退场/功能关闭：只 disable 自建灯（沿用 reset 的保守策略，不 Destroy）。
	// 同时丢弃尚未执行的建灯请求，避免关闭后仍有补光灯被建出来。
	// 调用方必须持有 g_mutex。
	bool ReleaseActorRigLocked(ActorTrack& track)
	{
		bool any = false;
		for (int role = 0; role < kActorRigLightsPerActor; ++role)
		{
			std::string name;
			if (!BuildActorRigLightName(track.id, role, name)) continue;
			LightInfo info;
			if (FindActorRigLightLocked(name, info))
			{
				g_disableQueue.push_back(info.id);
				any = true;
			}
			g_createQueue.erase(std::remove_if(g_createQueue.begin(), g_createQueue.end(),
				[&name](const CreateRequest& request) { return request.name == name; }),
				g_createQueue.end());
			track.lastQueueTick[role] = 0;
			track.rigPose[role] = {};
		}
		return any;
	}

	// Allocate missing key lights before spending slots on rim lights.
	void QueueMissingActorRigLightsLocked(int budget, ULONGLONG now)
	{
		const size_t actorCount = std::min(g_actors.size(), static_cast<size_t>(kMaxActorRigs));
		for (int role = 0; role < kActorRigLightsPerActor && budget > 0; ++role)
		{
			for (size_t index = 0; index < actorCount && budget > 0; ++index)
			{
				ActorTrack& track = g_actors[index];
				if (!track.transform) continue;
				std::string name;
				if (!BuildActorRigLightName(track.id, role, name)) continue;
				LightInfo existing;
				if (FindActorRigLightLocked(name, existing) || std::any_of(g_createQueue.begin(), g_createQueue.end(),
					[&](const CreateRequest& request) { return request.name == name; })) continue;
				if (track.lastQueueTick[role] != 0 && now - track.lastQueueTick[role] < kActorRigQueueIntervalMs) continue;
				track.lastQueueTick[role] = now;
				g_createQueue.push_back(MakeActorRigRequest(track, role));
				--budget;
			}
		}
	}

	// 主线程每帧：同步角色表 → 更新位姿 → 维护每角色的灯组。
	void MaintainActorMulti()
	{
		if (!kActorLightingEnabled || g_safeMode) return;
		// 场景加载/切换期间绝不遍历或写 Unity 对象（沿用 g_lastSceneChangeTick 挂起模式）。
		if (ActorSuspendedBySceneChange())
		{
			if (!g_actors.empty() || g_actorSeenCount.load(std::memory_order_relaxed) != 0)
			{
				g_actors.clear();
				ClearActorSeen();
				PublishActorMultiStatus("场景切换中，已暂停", 0, 0);
			}
			return;
		}
		const ULONGLONG now = GetTickCount64();
		const int seen = PruneActorSeen(now, kActorSeenTtlMs);
		// 场景挂起结束后先丢弃挂起期间遗留的指针，等下一帧回调重新登记，
		// 避免对已随场景卸载的角色 wrapper 调 IsAlive / GetComponent。
		if (g_actorMultiReacquire.exchange(false, std::memory_order_relaxed))
		{
			g_actors.clear();
			ClearActorSeen();
			PublishActorMultiStatus("场景已切换，重新识别角色", 0, 0);
			return;
		}

		// 同步 seen 表 -> 角色列表（只比较指针，没有 Unity 调用）。
		for (ActorTrack& track : g_actors) track.present = false;
		for (int index = 0; index < seen; ++index)
		{
			void* actor = g_actorSeen[index].load(std::memory_order_relaxed);
			if (!actor) continue;
			ActorTrack* found = nullptr;
			for (ActorTrack& track : g_actors)
				if (track.component == actor) { found = &track; break; }
			if (!found)
			{
				ActorTrack track;
				track.component = actor;
				track.id = ++g_actorIdSerial;
				track.lastSeenTick = now;
				g_actors.push_back(track);
				Log("[LTM] actor multi: enter id=%d ptr=%p count=%zu", track.id, actor, g_actors.size());
				found = &g_actors.back();
			}
			found->present = true;
			found->lastSeenTick = now;
		}
		std::vector<ActorTrack> expired;
		for (const ActorTrack& track : g_actors)
			if (!track.present && now - track.lastSeenTick >= kActorSeenTtlMs) expired.push_back(track);
		if (!expired.empty())
		{
			{
				std::lock_guard<std::mutex> lock(g_mutex);
				for (ActorTrack& track : expired) ReleaseActorRigLocked(track);
			}
			for (const ActorTrack& track : expired)
				Log("[LTM] actor multi: exit id=%d ptr=%p", track.id, track.component);
			g_actors.erase(std::remove_if(g_actors.begin(), g_actors.end(),
				[](const ActorTrack& track) { return !track.present; }), g_actors.end());
		}

		const bool enabled = g_actorMultiEnabled.load(std::memory_order_relaxed);
		if (!enabled)
		{
			if (g_actorMultiResetRequest.exchange(false, std::memory_order_relaxed))
			{
				bool released = false;
				{
					std::lock_guard<std::mutex> lock(g_mutex);
					for (ActorTrack& track : g_actors) released = ReleaseActorRigLocked(track) || released;
				}
				if (released) Log("[LTM] actor multi: rig lights disabled (rollback)");
				PublishActorMultiStatus("已关闭多人独立补光", static_cast<int>(g_actors.size()), 0);
			}
			else
			{
				PublishActorMultiStatus(g_actors.empty() ? "未识别到角色" : "待命（多人补光未开启）",
					static_cast<int>(g_actors.size()), 0);
			}
			return;
		}
		if (!g_api.ready)
		{
			PublishActorMultiStatus(g_actors.empty() ? "多人补光已开启，等待角色" : "等待运行时（API 未就绪）",
				static_cast<int>(g_actors.size()), 0);
			return;
		}
		if (g_actors.empty())
		{
			PublishActorMultiStatus("多人补光已开启，等待角色", 0, 0);
			return;
		}

		// 位姿：根位置/朝向每帧刷新；包围盒中心（身体位置）每 250ms 只轮转刷新 1 个角色，
		// 避免多人时每帧对每个角色做层级 GetComponent 扫描（Live 帧时间敏感）。
		for (ActorTrack& track : g_actors)
		{
			if (!IsAlive(track.component)) { track.transform = nullptr; continue; }
			if (!track.transform || !IsAlive(track.transform))
				track.transform = nullptr;
			if (!track.transform)
			{
				track.hasRootPosition = false;
				Vec3 center;
				void* root = nullptr;
				bool fromRenderer = false;
				if (ResolveActorCenter(track.component, center, root, fromRenderer))
				{
					track.transform = root;
					track.boundsCenter = center;
					track.lastBoundsTick = now;
				}
				if (!track.transform) continue;
			}
			Vec3 rootPosition;
			if (ReadVec3(g_api.methods.transformGetPosition, track.transform, rootPosition))
				UpdateActorRigRoot(track, rootPosition);
			Vec3 euler;
			if (ReadVec3(g_api.methods.transformGetEuler, track.transform, euler))
				track.yaw = euler.y;
			if (track.lastBoundsTick == 0)
				track.boundsCenter = Vec3{ track.rootPosition.x, track.rootPosition.y + 1.0f, track.rootPosition.z };
		}
		{
			// Resolve each actor's character promptly instead of waiting for its turn in the
			// rotating bounds pass, otherwise one idol keeps an empty name for seconds.
			static ULONGLONG lastCharacterPass = 0;
			if (now - lastCharacterPass >= 500)
			{
				lastCharacterPass = now;
				for (ActorTrack& track : g_actors)
				{
					if (!track.character.empty()) continue;
					if (track.componentId == 0 && track.transform) track.componentId = GetInstanceId(track.component);
					std::lock_guard<std::mutex> nameLock(g_actorMultiMutex);
					const auto byId = g_actorCharacterByInstance.find(track.componentId);
					if (track.componentId != 0 && byId != g_actorCharacterByInstance.end())
						track.character = byId->second;
					else
					{
						const auto byRoot = g_actorCharacterByInstance.find(track.rootGoId);
						if (track.rootGoId != 0 && byRoot != g_actorCharacterByInstance.end())
							track.character = byRoot->second;
					}
				}
			}
		}
		{
			static size_t boundsCursor = 0;
			static ULONGLONG lastBoundsPass = 0;
			if (!g_actors.empty() && now - lastBoundsPass >= kActorBoundsIntervalMs)
			{
				lastBoundsPass = now;
				ActorTrack& track = g_actors[boundsCursor % g_actors.size()];
				++boundsCursor;
				if (track.transform)
				{
					Vec3 center;
					void* root = nullptr;
					bool fromRenderer = false;
					if (ResolveActorCenter(track.component, center, root, fromRenderer))
					{
						track.boundsCenter = center;
						if (root && g_api.methods.componentGo)
						{
							if (void* rootGo = InvokeEx(root, g_api.methods.componentGo, nullptr).value)
								track.rootGoId = GetInstanceId(rootGo);
						}
						track.componentId = GetInstanceId(track.component);
						if (track.character.empty())
						{
							std::lock_guard<std::mutex> nameLock(g_actorMultiMutex);
							const auto byId = g_actorCharacterByInstance.find(track.componentId);
							if (track.componentId != 0 && byId != g_actorCharacterByInstance.end())
								track.character = byId->second;
							else
							{
								const auto byRoot = g_actorCharacterByInstance.find(track.rootGoId);
								if (track.rootGoId != 0 && byRoot != g_actorCharacterByInstance.end())
									track.character = byRoot->second;
							}
						}
						if (root && root != track.transform)
						{
							track.transform = root;
							track.hasRootPosition = false;
						}
						track.lastBoundsTick = now;
					}
				}
			}
		}

		// 灯组维护：先按预算建灯（每 tick 最多 2 盏由 ProcessQueuesLocked 控制），
		// 已存在的灯每帧跟随所属角色；新场景/刚进场时按名字查找，避免悬空指针。
		int rigged = 0;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			{
				std::lock_guard<std::mutex> settingsLock(g_actorMultiMutex);
				for (ActorTrack& track : g_actors)
				{
					const auto it = g_actorRigSettings.find(track.id);
					const auto settings = it == g_actorRigSettings.end() ? ActorRigSettings{} : it->second;
					std::copy_n(settings.enabled, kActorRigLightsPerActor, track.rigEnabled);
					std::copy_n(settings.intensity, kActorRigLightsPerActor, track.rigIntensity);
				}
			}
			const int freePoolSlots = static_cast<int>(std::count_if(g_lights.begin(), g_lights.end(),
				[](const LightInfo& light) { return IsUnreservedLightLocked(light) && IsAlive(light.component); }));
			const int committedSlots = static_cast<int>(g_createdIds.size() + g_createQueue.size());
			const int budget = ActorRigLightBudget(g_lightLimit.load(std::memory_order_relaxed),
				std::max(0, committedSlots - freePoolSlots), kMaxActorRigs * kActorRigLightsPerActor);
			QueueMissingActorRigLightsLocked(budget, now);
			for (size_t index = 0; index < g_actors.size() && static_cast<int>(index) < kMaxActorRigs; ++index)
			{
				ActorTrack& track = g_actors[index];
				if (!track.transform) continue;
				int actorLights = 0;
				for (int role = 0; role < kActorRigLightsPerActor; ++role)
				{
					std::string name;
					if (!BuildActorRigLightName(track.id, role, name)) continue;
					LightInfo info;
					if (!FindActorRigLightLocked(name, info)) continue;
					if (!info.component || !info.transform) continue;
					if (info.enabled != track.rigEnabled[role] && g_api.methods.behaviourSetEnabled)
					{
						bool enabledValue = track.rigEnabled[role];
						void* enabledArgs[]{ &enabledValue };
						if (InvokeOk(info.component, g_api.methods.behaviourSetEnabled, enabledArgs))
							for (LightInfo& light : g_lights) if (light.id == info.id) { light.enabled = enabledValue; break; }
					}
					if (std::fabs(info.intensity - track.rigIntensity[role]) > 1e-4f && g_api.methods.lightSetIntensity)
					{
						float intensityValue = track.rigIntensity[role];
						void* intensityArgs[]{ &intensityValue };
						if (InvokeOk(info.component, g_api.methods.lightSetIntensity, intensityArgs))
							for (LightInfo& light : g_lights) if (light.id == info.id) { light.intensity = intensityValue; break; }
					}
					Vec3 position, target;
					ComputeActorRigPose(track, role, position, target);
					auto& cache = track.rigPose[role];
					if (cache.NeedsWrite(info.id, info.transform, position, target, now))
					{
						const Quat rotation = LookRotationTowards(position, target);
						float positionValues[3]{ position.x, position.y, position.z };
						void* positionArgs[]{ positionValues };
						const bool positionWritten = InvokeOk(info.transform, g_api.methods.transformSetPosition, positionArgs);
						float rotationValues[4]{ rotation.x, rotation.y, rotation.z, rotation.w };
						void* rotationArgs[]{ rotationValues };
						const bool rotationWritten = InvokeOk(info.transform, g_api.methods.transformSetRotation, rotationArgs);
						if (positionWritten && rotationWritten)
						{
							cache = { info.transform, info.id, position, target, now };
							++g_actorRigPoseStats.written;
						}
						else
						{
							cache = {};
							++g_actorRigPoseStats.failed;
						}
					}
					else ++g_actorRigPoseStats.skipped;
					++actorLights;
				}
				if (actorLights > 0) ++rigged;
			}
		}
		char status[96]{};
		snprintf(status, sizeof(status), "多人独立补光：%d 个角色，%d 个已配灯（最多 %d 人）",
			static_cast<int>(g_actors.size()), rigged, kMaxActorRigs);
		PublishActorMultiStatus(status, static_cast<int>(g_actors.size()), rigged);
	}

	// 场景切换：自建灯随场景卸载销毁，只丢引用，绝不再触碰对象。
	// 调用方必须持有 g_mutex。
	void ResetActorMultiOnSceneChange()
	{
		g_actorRigPoseStats = {};
		g_actors.clear();
		ClearActorSeen();
		g_actorMultiReacquire.store(true, std::memory_order_relaxed);
		// 丢弃尚未执行的 actor 补光灯建灯请求，避免在新场景加载期间建灯。
		g_createQueue.erase(std::remove_if(g_createQueue.begin(), g_createQueue.end(),
			[](const CreateRequest& request) { return request.name.rfind("GakuLTM Actor ", 0) == 0; }),
			g_createQueue.end());
		PublishActorMultiStatus("场景已切换，等待角色", 0, 0);
	}

	// Reset/Shutdown：只 disable（RestoreAllLocked 随后会统一关掉所有自建灯）。
	// 调用方必须持有 g_mutex。
	void DisableActorMultiOnResetLocked()
	{
		RestoreMmdMaterials();
		for (ActorTrack& track : g_actors) ReleaseActorRigLocked(track);
		g_actors.clear();
		ClearActorSeen();
		g_actorMultiEnabled.store(false, std::memory_order_relaxed);
		g_actorMultiResetRequest.store(false, std::memory_order_relaxed);
		PublishActorMultiStatus("已复位", 0, 0);
	}

	const char* ActorExtraName(int index)
	{
		static const char* names[7] = {
			"lightColor", "shadeColorMultiply", "shadeColorAdditive", "rimColor",
			"mainLightAngle", "rimAngle", "rimPower"
		};
		return (index >= 0 && index < 7) ? names[index] : "";
	}

	void PublishActorInfo(bool found, const std::string& status)
	{
		bool changed = false;
		{
			std::lock_guard<std::mutex> lock(g_actorInfoMutex);
			changed = found != g_actorInfoFound || status != g_actorInfoStatus;
			g_actorInfoFound = found;
			g_actorInfoStatus = status;
		}
		if (changed) Log("[LTM] actor lighting status: found=%d %s", found ? 1 : 0, status.c_str());
	}

	bool ResolveActorParameters(void* parameter)
	{
		if (!parameter) return false;
		bool any = ResolveParameter(parameter, "additiveLightScale", g_actor.additive);
		for (int index = 0; index < 7; ++index)
			g_actor.extraValid[index] = ResolveParameter(parameter, ActorExtraName(index), g_actor.extra[index]);
		return any;
	}

	void SetActorVolumeActive(bool active)
	{
		if (!g_api.methods.setActive) return;
		for (void* object : g_actor.volumeObjects)
		{
			if (!object || !IsAlive(object)) continue;
			void* args[]{ &active };
			InvokeOk(object, g_api.methods.setActive, args);
		}
	}

	// 相机 volumeLayerMask 的第一个置位层（自建 Volume 必须在相机能看到层上）。
	int FindVolumeLayer()
	{
		Methods& m = g_api.methods;
		if (!m.cameraMain) return 0;
		void* camera = InvokeEx(nullptr, m.cameraMain, nullptr).value;
		if (!camera || !IsAlive(camera)) return 0;
		if (!m.componentGo) return 0;
		void* cameraGo = InvokeEx(camera, m.componentGo, nullptr).value;
		if (!cameraGo) return 0;
		if (!g_api.urpCameraDataClass) return 0;
		static void* getVolumeMask = nullptr;
		if (!getVolumeMask) getVolumeMask = Method(g_api.urpCameraDataClass, "get_volumeLayerMask", 0);
		void* typeObject = g_api.urpCameraDataTypeObject;
		if (!typeObject) typeObject = g_api.cameraTypeObject;
		void* cameraData = GetComponentDirect(cameraGo, typeObject);
		if (!cameraData || !IsAlive(cameraData)) return 0;
		int mask = 0;
		FieldRef maskField;
		if (FindFieldRef(cameraData, "volumeLayerMask", maskField))
			ReadField(cameraData, maskField, &mask);
		else if (getVolumeMask)
		{
			const Invocation value = InvokeEx(cameraData, getVolumeMask, nullptr);
			if (value.ok && value.value && g_api.unbox)
			{
				const int* data = static_cast<const int*>(g_api.unbox(value.value));
				if (data) mask = *data;
			}
		}
		for (int bit = 0; bit < 32; ++bit)
			if (mask & (1 << bit)) return bit;
		return 0;
	}

	bool WriteColorParam(const ParameterRef& parameter, const float value[4])
	{
		if (!parameter.valid) return false;
		const bool written = WriteField(parameter.object, parameter.value, value);
		const bool overridden = ParameterSetOverride(parameter, true);
		return written && overridden;
	}

	bool WriteVec2Param(const ParameterRef& parameter, float x, float y)
	{
		if (!parameter.valid) return false;
		float value[2]{ x, y };
		const bool written = WriteField(parameter.object, parameter.value, value);
		const bool overridden = ParameterSetOverride(parameter, true);
		return written && overridden;
	}

	bool WriteFloatParam(const ParameterRef& parameter, float value)
	{
		if (!parameter.valid) return false;
		const bool written = WriteField(parameter.object, parameter.value, &value);
		const bool overridden = ParameterSetOverride(parameter, true);
		return written && overridden;
	}

	// 读取自建 VLActorParameter 的类默认值（创建后、写入前调用）。
	// 这相当于游戏 C# 字段初始值，未必等于游戏自带 Volume 的实际数值，但比硬编码常量更接近原生。
	void CaptureParameterDefaults(void* parameter)
	{
		ActorParamSet set;
		set.additiveValid = ResolveParameter(parameter, "additiveLightScale", set.additive);
		if (set.additiveValid) ReadField(set.additive.object, set.additive.value, &set.nativeAdditive);
		for (int extra = 0; extra < 7; ++extra)
		{
			set.extraValid[extra] = ResolveParameter(parameter, ActorExtraName(extra), set.extra[extra]);
			if (set.extraValid[extra]) ReadField(set.extra[extra].object, set.extra[extra].value, set.nativeExtra[extra]);
		}
		g_actor.classDefaults = set;
		g_actor.classDefaultsCaptured = true;
		Log("[LTM] actor class defaults additive=%.2f light=(%.2f,%.2f,%.2f) shade=(%.2f,%.2f,%.2f) shadeAdd=(%.2f,%.2f,%.2f) rim=(%.2f,%.2f,%.2f)",
			set.nativeAdditive,
			set.nativeExtra[0][0], set.nativeExtra[0][1], set.nativeExtra[0][2],
			set.nativeExtra[1][0], set.nativeExtra[1][1], set.nativeExtra[1][2],
			set.nativeExtra[2][0], set.nativeExtra[2][1], set.nativeExtra[2][2],
			set.nativeExtra[3][0], set.nativeExtra[3][1], set.nativeExtra[3][2]);
	}

	// 发现游戏自带的 VLActorParameter 实例并读取默认值。
	// 游戏里人物不同部位可能引用不同参数实例（正是之前「头发一半有光一半没光」的根源），
	// 找到后统一写入同一套目标值，保证整体观感一致。
	void DiscoverNativeActorParameters(void* ourProfile)
	{
		g_actor.nativeSets.clear();
		g_actor.nativeDiscovered = true;
		g_actorNativeCount.store(0, std::memory_order_relaxed);
		if (!g_api.ready || !g_api.volumeTypeObject || !g_api.actorLightClass || !g_api.methods.getComponent) return;
		const std::vector<void*> objects = CollectSceneGameObjects(4000);
		int volumes = 0;
		for (void* go : objects)
		{
			if (!go || !IsAlive(go)) continue;
			const std::string name = GetName(go);
			if (name.rfind("GakuLTM", 0) == 0) continue; // 跳过自己创建的 Volume
			// 只对名字里带 volume 的对象调 GetComponent，减少场景切换期间触碰对象的次数
			std::string lowered;
			lowered.reserve(name.size());
			for (char ch : name) lowered.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(ch))));
			if (lowered.find("volume") == std::string::npos) continue;
			void* volume = GetComponentDirect(go, g_api.volumeTypeObject);
			if (!volume || !IsAlive(volume)) continue;
			++volumes;
			if (volumes > 24) break;
			FieldRef profileField;
			if (!FindFieldRef(volume, "profile", profileField)) continue;
			void* profile = nullptr;
			if (!ReadField(volume, profileField, &profile) || !profile) continue;
			if (ourProfile && profile == ourProfile) continue;
			FieldRef componentsField;
			if (!FindFieldRef(profile, "components", componentsField)) continue;
			void* list = nullptr;
			if (!ReadField(profile, componentsField, &list) || !list) continue;
			FieldRef sizeField, itemsField;
			if (!FindFieldRef(list, "_size", sizeField) || !FindFieldRef(list, "_items", itemsField)) continue;
			int count = 0;
			if (!ReadField(list, sizeField, &count) || count <= 0 || count > 512) continue;
			if (volumes <= 10) Log("[LTM] native volume '%s' profile=%p components=%d", name.c_str(), profile, count);
			void* array = nullptr;
			if (!ReadField(list, itemsField, &array) || !array) continue;
			void** items = reinterpret_cast<void**>(static_cast<char*>(array) + 0x20);
			for (int index = 0; index < count && g_actor.nativeSets.size() < 8; ++index)
			{
				void* component = items[index];
				if (!component) continue;
				void* klass = g_api.objectClassOf ? g_api.objectClassOf(component) : nullptr;
				bool match = false;
				for (int depth = 0; klass && depth < 8; ++depth)
				{
					if (klass == g_api.actorLightClass) { match = true; break; }
					klass = g_api.classParent ? g_api.classParent(klass) : nullptr;
				}
				if (!match) continue;
				ActorParamSet set;
				set.additiveValid = ResolveParameter(component, "additiveLightScale", set.additive);
				if (set.additiveValid) ReadField(set.additive.object, set.additive.value, &set.nativeAdditive);
				for (int extra = 0; extra < 7; ++extra)
				{
					set.extraValid[extra] = ResolveParameter(component, ActorExtraName(extra), set.extra[extra]);
					if (set.extraValid[extra]) ReadField(set.extra[extra].object, set.extra[extra].value, set.nativeExtra[extra]);
				}
				g_actor.nativeSets.push_back(set);
				Log("[LTM] native actor param captured from volume '%s'", name.c_str());
			}
		}
		g_actor.nativeSceneHandle = ActiveSceneHandle();
		g_actorNativeCount.store(static_cast<int>(g_actor.nativeSets.size()), std::memory_order_relaxed);
		if (!g_actor.nativeSets.empty())
		{
			const ActorParamSet& first = g_actor.nativeSets[0];
			Log("[LTM] native actor params found=%zu volumes=%d additive=%.2f light=(%.2f,%.2f,%.2f) shade=(%.2f,%.2f,%.2f)",
				g_actor.nativeSets.size(), volumes, first.nativeAdditive,
				first.nativeExtra[0][0], first.nativeExtra[0][1], first.nativeExtra[0][2],
				first.nativeExtra[1][0], first.nativeExtra[1][1], first.nativeExtra[1][2]);
		}
		else
		{
			Log("[LTM] native actor params found=0 volumes=%d (fallback defaults)", volumes);
		}
	}

	// 安全门控：只在场景切换 3 秒后、且尚未发现过时，才做一次场景遍历。
	// （场景加载/切换过程中遍历 Volume 会崩，这个门控是 0.9.85 崩溃后的修复。）
	void MaybeDiscoverNativeActorParameters()
	{
		if (!kNativeActorDiscoveryEnabled || g_actor.nativeDiscovered || !g_actor.found) return;
		const ULONGLONG now = GetTickCount64();
		const ULONGLONG changed = g_lastSceneChangeTick.load(std::memory_order_relaxed);
		if (changed != 0 && now - changed < 3000) return;
		DiscoverNativeActorParameters(nullptr);
	}

	// 关闭人物打光时把游戏自带参数写回原值，避免影响其它场景/后续演出。
	void RestoreNativeActorParameters()
	{
		if (g_actor.nativeSets.empty()) return;
		// 场景已切换时不写回（对象可能已卸载），只清空引用。
		const int sceneNow = g_lastActiveSceneHandle;
		if (g_actor.nativeSceneHandle != 0 && sceneNow != 0 && sceneNow != g_actor.nativeSceneHandle)
		{
			g_actor.nativeSets.clear();
			g_actor.nativeSceneHandle = 0;
			g_actorNativeCount.store(0, std::memory_order_relaxed);
			return;
		}
		for (const ActorParamSet& set : g_actor.nativeSets)
		{
			if (set.additiveValid) WriteFloatParam(set.additive, set.nativeAdditive);
			for (int extra = 0; extra < 7; ++extra)
			{
				if (!set.extraValid[extra]) continue;
				if (extra == 4 || extra == 5) WriteVec2Param(set.extra[extra], set.nativeExtra[extra][0], set.nativeExtra[extra][1]);
				else if (extra == 6) WriteFloatParam(set.extra[extra], set.nativeExtra[extra][0]);
				else WriteColorParam(set.extra[extra], set.nativeExtra[extra]);
			}
		}
		Log("[LTM] native actor params restored=%zu", g_actor.nativeSets.size());
		g_actor.nativeSets.clear();
		g_actor.nativeDiscovered = false;
		g_actorNativeCount.store(0, std::memory_order_relaxed);
	}

	// 环境自适应：场景越暗，附加光倍率越高，保证人物在暗场也能被补光；亮场则收敛。
	float ActorAdaptiveTarget(float average)
	{
		if (average <= 0.05f) return 1.8f;
		if (average < 0.2f) return 1.8f - (average - 0.05f) / 0.15f * 0.3f;
		if (average < 0.6f) return 1.5f - (average - 0.2f) / 0.4f * 0.25f;
		if (average < 2.0f) return 1.25f - (average - 0.6f) / 1.4f * 0.35f;
		return 0.9f;
	}

	float SmoothActorAdaptive(float current, float target, ULONGLONG elapsedMs)
	{
		const float step = 1.0f - std::exp(-static_cast<float>(std::min<ULONGLONG>(elapsedMs, 100)) / 450.0f);
		return current + (target - current) * step;
	}

	float SampleNativeLightIntensityLocked()
	{
		float sum = 0.0f;
		int count = 0;
		for (const LightInfo& light : g_lights)
		{
			if (!light.component || g_createdIds.count(light.id)) continue;
			if (!light.enabled && !g_sceneDimmed.count(light.id)) continue;
			if (!std::isfinite(light.intensity)) continue;
			sum += std::max(0.0f, light.intensity);
			++count;
		}
		return count ? sum / static_cast<float>(count) : 0.0f;
	}

	float ComputeActorAdaptive()
	{
		const ULONGLONG now = GetTickCount64();
		if (g_actor.adaptiveAt == 0 || now - g_actor.adaptiveAt >= 2000)
		{
			g_actor.adaptiveAt = now;
			std::lock_guard<std::mutex> lock(g_mutex);
			g_actor.adaptiveTarget = ActorAdaptiveTarget(SampleNativeLightIntensityLocked());
		}
		const auto elapsed = g_actor.adaptiveUpdateAt ? now - g_actor.adaptiveUpdateAt : 0;
		g_actor.adaptiveUpdateAt = now;
		g_actor.adaptive = SmoothActorAdaptive(g_actor.adaptive, g_actor.adaptiveTarget, elapsed);
		g_actorAdaptiveFactor.store(g_actor.adaptive, std::memory_order_relaxed);
		return g_actor.adaptive;
	}

	bool EnsureActorVolume()
	{
		Methods& m = g_api.methods;
		if (!g_actor.volumeObjects.empty() && g_actor.volumeObjects[0] && IsAlive(g_actor.volumeObjects[0]))
		{
			SetActorVolumeActive(true);
			g_actor.found = true;
			MaybeDiscoverNativeActorParameters();
			return true;
		}
		g_actor.volumeObjects.clear();
		g_actor.volumeObject = nullptr;
		g_actor.volumeComponent = nullptr;
		g_actor.found = false;
		if (!g_api.volumeClass || !g_api.actorLightClass || !g_api.volumeTypeObject ||
			!g_api.actorLightTypeObject || !g_api.volumeProfileTypeObject ||
			!g_api.objectNew || !g_api.gameObjectClass || !m.goCtor || !m.addComponent ||
			!m.setActive || !m.goSetLayer)
		{
			PublishActorInfo(false, "缺少创建人物打光 Volume 的接口");
			return false;
		}
		static void* createProfile = nullptr;
		static void* profileAdd = nullptr;
		static void* volumeSetProfile = nullptr;
		static void* volumeSetGlobal = nullptr;
		if (!createProfile)
		{
			if (g_api.scriptableObjectClass) createProfile = Method(g_api.scriptableObjectClass, "CreateInstance", 1);
			if (g_api.volumeProfileClass) profileAdd = Method(g_api.volumeProfileClass, "Add", 2);
			if (g_api.volumeClass)
			{
				volumeSetProfile = Method(g_api.volumeClass, "set_profile", 1);
				volumeSetGlobal = Method(g_api.volumeClass, "set_isGlobal", 1);
			}
		}
		if (!createProfile || !profileAdd || !volumeSetProfile || !volumeSetGlobal)
		{
			PublishActorInfo(false, "VolumeProfile/ScriptableObject 接口解析失败");
			return false;
		}
		void* name = g_api.stringNew ? g_api.stringNew("GakuLTM Actor Lighting") : nullptr;
		if (!name) return false;
		// VolumeProfile：ScriptableObject.CreateInstance(VolumeProfile)
		void* profileTypeArg = g_api.volumeProfileTypeObject;
		void* profileArgs[]{ profileTypeArg };
		const Invocation created = InvokeEx(nullptr, createProfile, profileArgs);
		void* profile = created.ok ? created.value : nullptr;
		if (!profile) { Log("[LTM] actor volume: CreateInstance(VolumeProfile) failed"); return false; }
		// profile.Add(VLActorParameter, false)
		bool overrideAll = false;
		void* addArgs[]{ g_api.actorLightTypeObject, &overrideAll };
		const Invocation added = InvokeEx(profile, profileAdd, addArgs);
		void* parameter = added.ok ? added.value : nullptr;
		if (!parameter) { Log("[LTM] actor volume: profile.Add(VLActorParameter) failed"); return false; }
		CaptureParameterDefaults(parameter);
		// 不同相机（尤其 Live 拍摄相机）volumeLayerMask 不同，
		// 因此在 32 个层各放一份相同 Profile 的 Volume，保证任意相机都能采样到。
		using AddFn = void* (*)(void*, void*);
		g_actor.volumeObjects.clear();
		void* firstVolume = nullptr;
		void* firstObject = nullptr;
		FieldRef weightField, priorityField;
		for (int layer = 0; layer < 32; ++layer)
		{
			void* go = g_api.objectNew(g_api.gameObjectClass);
			if (!go) continue;
			void* ctorArgs[]{ name };
			if (!InvokeOk(go, m.goCtor, ctorArgs)) continue;
			bool inactive = false;
			void* inactiveArgs[]{ &inactive };
			InvokeOk(go, m.setActive, inactiveArgs);
			int layerValue = layer;
			void* layerArgs[]{ &layerValue };
			InvokeOk(go, m.goSetLayer, layerArgs);
			// GameObject.AddComponent(Volume) —— 直调（该游戏 runtime_invoke 对 Type 参数不可靠）
			void* volume = m.addComponent
				? reinterpret_cast<AddFn>(*reinterpret_cast<void**>(m.addComponent))(go, g_api.volumeTypeObject)
				: nullptr;
			if (!volume) continue;
			bool global = true;
			void* globalArgs[]{ &global };
			InvokeOk(volume, volumeSetGlobal, globalArgs);
			void* profileValue = profile;
			void* profileSetArgs[]{ profileValue };
			InvokeOk(volume, volumeSetProfile, profileSetArgs);
			if (FindFieldRef(volume, "weight", weightField)) { float weight = 1.0f; WriteField(volume, weightField, &weight); }
			if (FindFieldRef(volume, "priority", priorityField)) { float priority = 10000.0f; WriteField(volume, priorityField, &priority); }
			bool active = true;
			void* activeArgs[]{ &active };
			InvokeOk(go, m.setActive, activeArgs);
			g_actor.volumeObjects.push_back(go);
			if (!firstObject) { firstObject = go; firstVolume = volume; }
		}
		if (g_actor.volumeObjects.empty())
		{
			Log("[LTM] actor volume: 创建失败（0 个 Volume）");
			PublishActorInfo(false, "创建人物打光 Volume 失败");
			return false;
		}
		g_actor.additive = {};
		for (int index = 0; index < 7; ++index) { g_actor.extra[index] = {}; g_actor.extraValid[index] = false; }
		ResolveActorParameters(parameter);
		g_actor.volumeObject = firstObject;
		g_actor.volumeComponent = firstVolume;
		g_actor.found = true;
		Log("[LTM] actor volume created count=%zu parameter=%p", g_actor.volumeObjects.size(), parameter);
		PublishActorInfo(true, "已创建人物打光 Volume（priority=10000，全层）");
		return true;
	}

	// 场景切换/加载期间不要触碰 Unity 对象（历史崩溃点）：挂起人物打光写入与维护。
	bool ActorSuspendedBySceneChange()
	{
		const ULONGLONG changed = g_lastSceneChangeTick.load(std::memory_order_relaxed);
		if (changed == 0) return false;
		return GetTickCount64() - changed < 3000;
	}

	float ActorAdditiveWithFill(float baseline, float requested, float adaptive)
	{
		if (!std::isfinite(baseline)) baseline = 1.0f;
		return std::clamp(baseline + requested * adaptive, 0.0f, 4.0f);
	}

	void MaintainActorLighting()
	{
		if (!kActorLightingEnabled || g_safeMode) return;
		if (ActorSuspendedBySceneChange()) return;
		const bool enabled = g_actorEnabledRequest.load(std::memory_order_relaxed);
		if (!enabled)
		{
			if (g_actor.found || g_actor.volumeObject || !g_actor.volumeObjects.empty())
			{
				SetActorVolumeActive(false);
				RestoreNativeActorParameters();
				// 必须彻底丢弃引用：否则每帧都会重复关停 32 个 Volume 并刷日志，
				// 切场景时会在 Unity 场景卸载过程中反复 setActive 导致崩溃。
				g_actor.found = false;
				g_actor.volumeObjects.clear();
				g_actor.volumeObject = nullptr;
				g_actor.volumeComponent = nullptr;
				g_actor.additive = {};
				for (int index = 0; index < 7; ++index)
				{
					g_actor.extra[index] = {};
					g_actor.extraValid[index] = false;
				}
				PublishActorInfo(false, "已关闭人物打光");
				Log("[LTM] actor lighting restored");
			}
			g_actorRestoreRequest.store(false, std::memory_order_relaxed);
			return;
		}
		if (g_actorResolveRequest.exchange(false, std::memory_order_relaxed))
		{
			g_actor.nextResolve = std::chrono::steady_clock::time_point{};
			g_actor.nativeDiscovered = false;
		}
		const auto now = std::chrono::steady_clock::now();
		if (now < g_actor.nextResolve) return;
		g_actor.nextResolve = now + std::chrono::seconds(5);
		EnsureActorVolume();
		MaybeDiscoverNativeActorParameters();
	}

	bool ActorWriteExtraColor(int index, float r, float g, float b, float a)
	{
		if (index < 0 || index >= 7 || !g_actor.extraValid[index]) return false;
		float value[4]{ r, g, b, a };
		const bool written = WriteField(g_actor.extra[index].object, g_actor.extra[index].value, value);
		const bool overridden = ParameterSetOverride(g_actor.extra[index], true);
		return written && overridden;
	}

	bool ActorWriteExtraVec2(int index, float x, float y)
	{
		if (index < 0 || index >= 7 || !g_actor.extraValid[index]) return false;
		float value[2]{ x, y };
		const bool written = WriteField(g_actor.extra[index].object, g_actor.extra[index].value, value);
		const bool overridden = ParameterSetOverride(g_actor.extra[index], true);
		return written && overridden;
	}

	bool ActorWriteExtraFloat(int index, float number)
	{
		if (index < 0 || index >= 7 || !g_actor.extraValid[index]) return false;
		const bool written = WriteField(g_actor.extra[index].object, g_actor.extra[index].value, &number);
		const bool overridden = ParameterSetOverride(g_actor.extra[index], true);
		return written && overridden;
	}

	struct ActorColorSum
	{
		float r = 0.0f, g = 0.0f, b = 0.0f, w = 0.0f;
		void Add(const Color& color, float intensity)
		{
			if (intensity <= 0.001f) return;
			r += color.r * intensity;
			g += color.g * intensity;
			b += color.b * intensity;
			w += intensity;
		}
		bool Normalize(Color& out) const
		{
			if (w <= 0.001f) return false;
			out = Color{ r / w, g / w, b / w, 1.0f };
			return true;
		}
	};

	// 在角色层级里收集渲染器（最多 64 个，去重）。
	void CollectActorRenderers(void* actor, std::vector<void*>& out)
	{
		out.clear();
		if (!actor || !IsAlive(actor) || !g_api.methods.componentTransform || !g_api.methods.getComponent) return;
		void* root = InvokeEx(actor, g_api.methods.componentTransform, nullptr).value;
		if (!root) return;
		std::vector<void*> queue{ root };
		for (size_t index = 0; index < queue.size() && index < 160 && out.size() < 64; ++index)
		{
			void* transform = queue[index];
			if (!transform || !IsAlive(transform)) continue;
			if (g_api.methods.componentGo)
			{
				if (void* go = InvokeEx(transform, g_api.methods.componentGo, nullptr).value)
				{
					if (void* renderer = GetComponentDirect(go, g_api.rendererTypeObject))
						if (IsAlive(renderer)) out.push_back(renderer);
				}
			}
			if (g_api.methods.transformGetChildCount && g_api.methods.transformGetChild)
			{
				int count = 0;
				if (ReadInt(g_api.methods.transformGetChildCount, transform, count))
					for (int child = 0; child < count && child < 16; ++child)
					{
						void* args[]{ &child };
						if (void* childTransform = InvokeEx(transform, g_api.methods.transformGetChild, args).value)
							queue.push_back(childTransform);
					}
			}
		}
	}

	void* FindClassAnywhere(const char* ns, const char* name)
	{
		if (!g_classFromName || !g_assemblyImage || !g_imageName || !g_assemblies) return nullptr;
		return FindClassInAnyImage(g_classFromName, g_assemblies, g_assemblyCount, g_assemblyImage, ns, name);
	}

	// 从 <plugins>/GakuLTM/mmd.bundle 加载外部 MMD 材质 shader（LoadAllAssets 后按类型挑 Shader）。
	void* EnsureMmdShaderViaSrm()
	{
		if (g_mmdBundleShader)
		{
			if (IsAlive(g_mmdBundleShader)) return g_mmdBundleShader;
			// 场景切换后 SRM 卸载了 bundle：绝不在这里重新加载（场景加载中途调 loadShader 会崩），
			// 直接放弃，等用户场景稳定后重新开关一次。
			Log("[LTM] srm assets: cached shader died -> mmd materials stay off");
			g_mmdBundleShader = nullptr;
			return nullptr;
		}
		if (!g_srmAssetsQueried)
		{
			g_srmAssetsQueried = true;
			if (!g_host || !g_host->queryService) { Log("[LTM] srm assets: no host service"); return nullptr; }
			SrmAssetApiV1 api{};
			const GakuStatus status = g_host->queryService(g_host->hostContext, kSrmAssetService,
				kSrmAssetApiVersion, sizeof(api), &api);
			if (status != GAKU_OK || !IsCompatibleSrmAssetApi(api))
			{
				Log("[LTM] srm assets: unavailable status=%d load=%p", static_cast<int>(status), api.loadShader);
				return nullptr;
			}
			g_srmAssets = api;
			Log("[LTM] srm assets: connected v%u size=%u", api.version, api.size);
		}
		if (!g_srmAssets.loadShader) return nullptr;
		const std::wstring wide = g_dataDir + L"\\mmd.bundle";
		std::error_code error;
		if (!std::filesystem::exists(std::filesystem::path(wide), error))
		{
			Log("[LTM] srm assets: bundle missing");
			return nullptr;
		}

		const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
		std::string path(static_cast<size_t>(needed > 0 ? needed : 0), '\0');
		if (needed > 0)
			WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), path.data(), needed, nullptr, nullptr);
		void* shader = g_srmAssets.loadShader(path.c_str(), "Assets/GakuLTM/MmdLight.shader");
		if (!shader)
		{
			Log("[LTM] srm assets: named load failed, trying first shader");
			shader = g_srmAssets.loadShader(path.c_str(), nullptr);
		}
		if (shader)
		{
			g_mmdBundleShader = shader;
			Log("[LTM] srm assets: shader=%p name='%s'", shader, GetName(shader).c_str());
		}
		else
		{
			Log("[LTM] srm assets: loadShader returned null");
		}
		return g_mmdBundleShader;
	}

	void* ResolveMmdShader()
	{
		return EnsureMmdShaderViaSrm();
	}

	// 把我们灯光的方向/颜色推给外部 shader（10Hz，调用方已限频）。
	// Unity exposes both string and property-ID overloads with the same arity.
	void* StringPropertyMethod(void* klass, const char* name, uint32_t count)
	{
		const auto module = GetModuleHandleW(L"GameAssembly.dll");
		if (!module || !klass || !g_api.typeCodeOf) return nullptr;
		const auto methods = reinterpret_cast<void* (*)(void*, void**)>(GetProcAddress(module, "il2cpp_class_get_methods"));
		const auto methodName = reinterpret_cast<const char* (*)(void*)>(GetProcAddress(module, "il2cpp_method_get_name"));
		const auto parameterCount = reinterpret_cast<uint32_t (*)(void*)>(GetProcAddress(module, "il2cpp_method_get_param_count"));
		const auto parameter = reinterpret_cast<void* (*)(void*, uint32_t)>(GetProcAddress(module, "il2cpp_method_get_param"));
		if (!methods || !methodName || !parameterCount || !parameter) return nullptr;
		void* iterator = nullptr;
		while (void* method = methods(klass, &iterator))
		{
			const char* current = methodName(method);
			if (!current || strcmp(current, name) || parameterCount(method) != count) continue;
			if (void* type = parameter(method, 0); type && g_api.typeCodeOf(type) == 0x0e) return method;
		}
		return nullptr;
	}

	bool UpdateMmdMaterialParameters(void* material)
	{
		static void* setFloat = StringPropertyMethod(g_api.materialClass, "SetFloat", 2);
		if (!setFloat || !g_api.stringNew || !IsAlive(material)) return false;
		struct Parameter { const char* name; float value; };
		Parameter parameters[] = {
			{ "_RimPower", std::clamp(g_mmdRimPower.load(), 0.5f, 8.0f) },
			{ "_RimStrength", std::clamp(g_mmdRimStrength.load(), 0.0f, 3.0f) },
			{ "_Ambient", std::clamp(g_mmdAmbient.load(), 0.0f, 1.0f) },
			{ "_FillStrength", std::clamp(g_mmdFillScale.load(), 0.0f, 1.0f) },
		};
		if (g_mmdRimPower.load() <= 0.0f) parameters[0].value = 2.6f;
		if (g_mmdFillScale.load() < 0.0f) parameters[3].value = 0.3f;
		for (auto& parameter : parameters)
		{
			void* text = g_api.stringNew(parameter.name);
			if (!text) return false;
			void* args[]{ text, &parameter.value };
			if (!InvokeOk(material, setFloat, args)) return false;
		}
		return true;
	}

	void UpdateMmdLightingGlobals()
	{
		if (!g_mmdBundleShader || !g_api.shaderClass) return;
		// 场景切换/加载期间不碰相机与灯光对象（会踩到正在销毁的包装对象）
		if (ActorSuspendedBySceneChange()) return;
		static void* setGlobalVector = nullptr;
		static void* setGlobalColor = nullptr;
		static void* setGlobalFloat = nullptr;
		if (!setGlobalVector) setGlobalVector = StringPropertyMethod(g_api.shaderClass, "SetGlobalVector", 2);
		if (!setGlobalColor) setGlobalColor = StringPropertyMethod(g_api.shaderClass, "SetGlobalColor", 2);
		if (!setGlobalFloat) setGlobalFloat = StringPropertyMethod(g_api.shaderClass, "SetGlobalFloat", 2);
		if (!setGlobalVector || !setGlobalColor || !g_api.stringNew) return;

		float keyDir[4]{ 0.0f, 1.0f, 0.0f, 0.0f };
		float rimDir[4]{ 0.0f, 0.5f, -1.0f, 0.0f };
		float fillDir[4]{ 0.0f, 0.5f, 1.0f, 0.0f };
		Color keyColor{ 1.0f, 0.95f, 0.9f, 1.0f };
		Color rimColor{ 0.6f, 0.75f, 1.0f, 1.0f };
		Color fillColor{ 0.5f, 0.6f, 0.8f, 1.0f };
		const float ax = g_actorX.load(std::memory_order_relaxed);
		const float ay = g_actorY.load(std::memory_order_relaxed);
		const float az = g_actorZ.load(std::memory_order_relaxed);
		bool hasKey = false, hasRim = false, hasFill = false;
		float fallbackDir[3]{ 0.0f, 1.0f, 0.0f };
		Color fallbackColor{ 1.0f, 0.95f, 0.9f, 1.0f };
		bool hasFallback = false;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			for (const Track& track : g_tracks)
			{
				if (!track.resolved || !track.transform || !g_api.methods.transformGetPosition) continue;
				Vec3 lightPos;
				if (!ReadVec3(g_api.methods.transformGetPosition, track.transform, lightPos)) continue;
				float dir[3]{ lightPos.x - ax, lightPos.y - ay, lightPos.z - az };
				const float length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
				if (length < 0.001f) continue;
				dir[0] /= length; dir[1] /= length; dir[2] /= length;
				if (track.actorRole == 1 && !hasKey) { keyDir[0] = dir[0]; keyDir[1] = dir[1]; keyDir[2] = dir[2]; keyColor = track.color; hasKey = true; }
				if (!hasFallback && track.intensity > 0.01f)
				{
					fallbackDir[0] = dir[0]; fallbackDir[1] = dir[1]; fallbackDir[2] = dir[2];
					fallbackColor = track.color;
					hasFallback = true;
				}
				else if (track.actorRole == 2 && !hasRim) { rimDir[0] = dir[0]; rimDir[1] = dir[1]; rimDir[2] = dir[2]; rimColor = track.color; hasRim = true; }
				else if (track.actorRole == 0 && !hasFill) { fillDir[0] = dir[0]; fillDir[1] = dir[1]; fillDir[2] = dir[2]; fillColor = track.color; hasFill = true; }
			}
		}
		if (!hasKey && hasFallback)
		{
			keyDir[0] = fallbackDir[0]; keyDir[1] = fallbackDir[1]; keyDir[2] = fallbackDir[2];
			keyColor = fallbackColor;
			hasKey = true;
		}
		// 主光方向偏向镜头，保证正面有光（MMD 布光习惯：主光在镜头侧 45°）
		if (g_api.cameraClass)
		{
			static void* getMain = nullptr;
			if (!getMain) getMain = Method(g_api.cameraClass, "get_main", 0);
			if (getMain)
			{
				static void* cachedCamera = nullptr;
				static ULONGLONG cachedAt = 0;
				const ULONGLONG nowTick = GetTickCount64();
				if (!cachedCamera || nowTick - cachedAt > 5000)
				{
					cachedCamera = InvokeEx(nullptr, getMain, nullptr).value;
					cachedAt = nowTick;
				}
				void* camera = cachedCamera;
				if (camera && IsAlive(camera) && g_api.methods.componentTransform)
				{
					void* cameraTransform = InvokeEx(camera, g_api.methods.componentTransform, nullptr).value;
					Vec3 cameraPos;
					if (cameraTransform && IsAlive(cameraTransform) && ReadVec3(g_api.methods.transformGetPosition, cameraTransform, cameraPos))
					{
						float view[3]{ cameraPos.x - ax, cameraPos.y - ay, cameraPos.z - az };
						const float viewLength = std::sqrt(view[0] * view[0] + view[1] * view[1] + view[2] * view[2]);
						if (viewLength > 0.001f)
						{
							view[0] /= viewLength; view[1] /= viewLength; view[2] /= viewLength;
							// 固定三点布光（相对镜头），保证暗场也可见、滑块有效果
							const float up[3]{ 0.0f, 1.0f, 0.0f };
							float right[3]{ up[1] * view[2] - up[2] * view[1], up[2] * view[0] - up[0] * view[2], up[0] * view[1] - up[1] * view[0] };
							float rightLength = std::sqrt(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
							if (rightLength < 0.001f) { right[0] = 1.0f; right[1] = 0.0f; right[2] = 0.0f; rightLength = 1.0f; }
							right[0] /= rightLength; right[1] /= rightLength; right[2] /= rightLength;
							keyDir[0] = view[0] * 0.55f + up[0] * 0.45f - right[0] * 0.45f;
							keyDir[1] = view[1] * 0.55f + up[1] * 0.45f - right[1] * 0.45f;
							keyDir[2] = view[2] * 0.55f + up[2] * 0.45f - right[2] * 0.45f;
							rimDir[0] = -view[0] * 0.75f + up[0] * 0.35f;
							rimDir[1] = -view[1] * 0.75f + up[1] * 0.35f;
							rimDir[2] = -view[2] * 0.75f + up[2] * 0.35f;
							fillDir[0] = view[0] * 0.5f + right[0] * 0.6f + up[0] * 0.2f;
							fillDir[1] = view[1] * 0.5f + right[1] * 0.6f + up[1] * 0.2f;
							fillDir[2] = view[2] * 0.5f + right[2] * 0.6f + up[2] * 0.2f;
							for (float* dir : { keyDir, rimDir, fillDir })
							{
								const float length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
								if (length > 0.001f) { dir[0] /= length; dir[1] /= length; dir[2] /= length; }
							}
							keyColor = Color{ 1.0f, 0.97f, 0.93f, 1.0f };
							fillColor = Color{ 0.55f, 0.65f, 0.85f, 1.0f };
						}
					}
				}
			}
		}
		static ULONGLONG lastReport = 0;
		const ULONGLONG nowReport = GetTickCount64();
		if (nowReport - lastReport > 5000)
		{
			lastReport = nowReport;
			Log("[LTM] mmd lights key=(%.2f,%.2f,%.2f) found=%d rim=%d fill=%d",
				keyDir[0], keyDir[1], keyDir[2], hasKey ? 1 : 0, hasRim ? 1 : 0, hasFill ? 1 : 0);
		}
		struct { const char* name; float* value; } vectors[] = {
			{ "_LTMKeyDir", keyDir }, { "_LTMRimDir", rimDir }, { "_LTMFillDir", fillDir } };
		for (const auto& item : vectors)
		{
			void* text = g_api.stringNew(item.name);
			if (!text) continue;
			void* args[]{ text, item.value };
			InvokeEx(nullptr, setGlobalVector, args);
		}
		if (setGlobalFloat && g_api.stringNew)
		{
			struct { const char* name; float value; } floats[] = {
				{ "_LTMRimPower", g_mmdRimPower },
				{ "_LTMRimStrength", g_mmdRimStrength.load() },
				{ "_LTMAmbientGlob", g_mmdAmbient },
				{ "_LTMFillScale", g_mmdFillScale } };
			for (const auto& item : floats)
			{
				void* text = g_api.stringNew(item.name);
				if (!text) continue;
				float value = item.value;
				void* args[]{ text, &value };
				InvokeEx(nullptr, setGlobalFloat, args);
			}
		}
		struct { const char* name; Color value; } colors[] = {
			{ "_LTMKeyColor", keyColor }, { "_LTMRimColor", rimColor }, { "_LTMFillColor", fillColor } };
		for (const auto& item : colors)
		{
			void* text = g_api.stringNew(item.name);
			if (!text) continue;
			float rgba[4]{ item.value.r, item.value.g, item.value.b, 1.0f };
			void* args[]{ text, rgba };
			InvokeEx(nullptr, setGlobalColor, args);
		}
	}

	void RestoreMmdMaterials()
	{
		if (g_api.methods.rendererSetSharedMaterial)
			for (auto& entry : g_mmdSwapped)
			{
				bool restored = false;
				if (IsAlive(entry.renderer) && IsAlive(entry.original))
				{
					void* args[]{ entry.original };
					restored = InvokeOk(entry.renderer, g_api.methods.rendererSetSharedMaterial, args);
				}
				if (restored) DestroyGameObject(entry.replacement);
			}
		if (!g_mmdSwapped.empty()) Log("[LTM] mmd materials restored (%zu)", g_mmdSwapped.size());
		g_mmdSwapped.clear();
		g_mmdSceneHandle = 0;
		g_mmdMaterialsOn.store(false, std::memory_order_relaxed);
	}

	// 只替换“身体”主渲染器（体积/数量最多的一批里挑最大的），先验证观感。
	void ApplyMmdMaterials()
	{
		RestoreMmdMaterials();
		void* actor = g_actorPointer.load(std::memory_order_relaxed);
		if (!actor || !IsAlive(actor)) { Log("[LTM] mmd materials: no actor"); return; }
		void* shader = ResolveMmdShader();
		if (!IsAlive(shader))
		{
			Log("[LTM] mmd materials: shader unavailable");
			g_mmdMaterialsRequested.store(false, std::memory_order_relaxed);
			return;
		}
		if (!g_api.methods.materialCtor || !g_api.methods.rendererSetSharedMaterial) return;

		static void* getSharedMaterial = nullptr;
		static void* getMainTexture = nullptr;
		static void* getColor = nullptr;
		static void* setTexture = nullptr;
		static void* setColor = nullptr;
		if (!getSharedMaterial) getSharedMaterial = Method(g_api.rendererClass, "get_sharedMaterial", 0);
		if (!getMainTexture) getMainTexture = Method(g_api.materialClass, "get_mainTexture", 0);
		if (!getColor) getColor = Method(g_api.materialClass, "get_color", 0);
		if (!setTexture) setTexture = StringPropertyMethod(g_api.materialClass, "SetTexture", 2);
		if (!setColor) setColor = StringPropertyMethod(g_api.materialClass, "SetColor", 2);
		if (!getSharedMaterial || !getMainTexture || !setTexture || !setColor) { Log("[LTM] mmd materials: api missing"); return; }

		std::vector<void*> renderers;
		CollectActorRenderers(actor, renderers);
		int swapped = 0;
		for (size_t index = 0; index < renderers.size() && swapped < 8; ++index)
		{
			void* renderer = renderers[index];
			if (!IsAlive(renderer)) continue;
			const Invocation original = InvokeEx(renderer, getSharedMaterial, nullptr);
			void* originalMaterial = original.ok ? original.value : nullptr;
			if (!IsAlive(originalMaterial)) continue;
			const std::string name = GetName(originalMaterial);
			if (!name.starts_with("m_bdy")) continue;

			void* texture = InvokeEx(originalMaterial, getMainTexture, nullptr).value;
			if (!IsAlive(texture)) { Log("[LTM] mmd renderer[%zu]: base texture unavailable, skipped", index); continue; }
			Color tint{ 1, 1, 1, 1 };
			ReadColor(getColor, originalMaterial, tint);

			void* material = g_api.objectNew(g_api.materialClass);
			if (!material) continue;
			void* ctorArgs[]{ shader };
			if (!InvokeOk(material, g_api.methods.materialCtor, ctorArgs)) { DestroyGameObject(material); continue; }

			void* texName = g_api.stringNew ? g_api.stringNew("_MainTex") : nullptr;
			void* colName = g_api.stringNew ? g_api.stringNew("_Color") : nullptr;
			void* texArgs[]{ texName, texture };
			void* colArgs[]{ colName, &tint };
			if (!texName || !colName || !InvokeOk(material, setTexture, texArgs) ||
				!InvokeOk(material, setColor, colArgs) || !UpdateMmdMaterialParameters(material))
			{
				Log("[LTM] mmd renderer[%zu]: material setup failed", index);
				DestroyGameObject(material);
				continue;
			}
			void* setArgs[]{ material };
			if (!InvokeOk(renderer, g_api.methods.rendererSetSharedMaterial, setArgs))
			{
				DestroyGameObject(material);
				continue;
			}
			g_mmdSwapped.push_back({ renderer, originalMaterial, material });
			++swapped;
		}
		g_mmdSceneHandle = g_lastActiveSceneHandle;
		g_mmdMaterialsOn.store(!g_mmdSwapped.empty(), std::memory_order_relaxed);
		if (g_mmdSwapped.empty()) g_mmdMaterialsRequested.store(false, std::memory_order_relaxed);
		else UpdateMmdLightingGlobals();
		Log("[LTM] mmd materials swapped=%d renderers=%zu", swapped, renderers.size());
	}

	void ClearMmdMaterialsOnSceneChange()
	{
		// Renderers and shader assets may already have been unloaded.
		g_mmdSwapped.clear();
		g_mmdSceneHandle = 0;
		g_mmdBundleShader = nullptr;
		g_mmdMaterialsOn.store(false, std::memory_order_relaxed);
		g_mmdMaterialsRequested.store(false, std::memory_order_relaxed);
	}

	void MaintainMmdMaterials()
	{
		if (ActorSuspendedBySceneChange()) return;
		const bool want = g_mmdMaterialsRequested.load(std::memory_order_relaxed);
		const bool have = g_mmdMaterialsOn.load(std::memory_order_relaxed);
		if (want && have)
		{
			static ULONGLONG lastGlobals = 0;
			const ULONGLONG now = GetTickCount64();
			if (now - lastGlobals >= 100)
			{
				lastGlobals = now;
				UpdateMmdLightingGlobals();
				for (const auto& entry : g_mmdSwapped) UpdateMmdMaterialParameters(entry.replacement);
			}
			return;
		}
		if (want == have) return;
		if (ActorSuspendedBySceneChange()) return;
		if (want)
		{
			// 角色还没出现时不要每帧重试（避免刷日志/浪费），2 秒后重试。
			static ULONGLONG lastAttempt = 0;
			const ULONGLONG now = GetTickCount64();
			if (now - lastAttempt < 2000) return;
			lastAttempt = now;
			ApplyMmdMaterials();
		}
		else RestoreMmdMaterials();
	}

	void ApplyActorLightingWrites()
	{
		if (!g_actorEnabledRequest.load(std::memory_order_relaxed) || !g_actor.found) return;
		if (ActorSuspendedBySceneChange()) return;
		// 人物 toon 参数不需要每帧写：10Hz 足够，避免逐帧分配造成的 GC/CPU 压力。
		static ULONGLONG lastActorWrite = 0;
		const ULONGLONG nowWrite = GetTickCount64();
		if (nowWrite - lastActorWrite < 100) return;
		lastActorWrite = nowWrite;
		if (g_actor.volumeObjects.empty() || !g_actor.volumeObjects[0] || !IsAlive(g_actor.volumeObjects[0]))
		{
			g_actor.found = false;
			g_actor.volumeObjects.clear();
			g_actor.volumeObject = nullptr;
			g_actor.volumeComponent = nullptr;
			g_actor.nativeSets.clear();
			g_actor.nativeDiscovered = false;
			g_actorNativeCount.store(0, std::memory_order_relaxed);
			g_actorAdaptiveFactor.store(1.0f, std::memory_order_relaxed);
			g_actor.additive = {};
			for (int index = 0; index < 7; ++index) { g_actor.extra[index] = {}; g_actor.extraValid[index] = false; }
			return;
		}
		const float requested = std::clamp(g_actorAdditiveRequest.load(std::memory_order_relaxed), 0.0f, 4.0f);
		const float adaptive = ComputeActorAdaptive();
		// 附加光基准：优先游戏原生默认值（item 12），再叠加面板请求 × 环境自适应倍率（item 14）。
		float baseAdditive = 1.0f;
		if (!g_actor.nativeSets.empty() && g_actor.nativeSets[0].additiveValid)
			baseAdditive = g_actor.nativeSets[0].nativeAdditive;
		else if (g_actor.classDefaultsCaptured && g_actor.classDefaults.additiveValid)
			baseAdditive = g_actor.classDefaults.nativeAdditive;
		const float finalAdditive = ActorAdditiveWithFill(baseAdditive, requested, adaptive);
		const bool overrideWritten = ParameterSetOverride(g_actor.additive, true);
		const bool valueWritten = ParameterSetFloat(g_actor.additive, finalAdditive);
		// 场景已切换时立即丢弃原生参数集，避免写已卸载对象（0.9.85 崩溃修复）。
		const int sceneNow = g_lastActiveSceneHandle;
		if (g_actor.nativeSceneHandle != 0 && sceneNow != 0 && sceneNow != g_actor.nativeSceneHandle)
		{
			Log("[LTM] native actor params dropped (scene changed %d -> %d)", g_actor.nativeSceneHandle, sceneNow);
			g_actor.nativeSets.clear();
			g_actor.nativeSceneHandle = 0;
			g_actorNativeCount.store(0, std::memory_order_relaxed);
		}
		for (const ActorParamSet& native : g_actor.nativeSets)
			if (native.additiveValid)
				WriteFloatParam(native.additive, ActorAdditiveWithFill(native.nativeAdditive, requested, adaptive));
		// v0.9.87：人物 toon 光照默认完全不覆盖（颜色/角度/轮廓交还游戏原生），
		// 只保留 additiveLightScale 附加光通道。这样头发/皮肤走原生着色，
		// 发束之间不会出现「一半被我们的光染、一半还是原生」的生硬过渡。
		const float styleStrength = std::clamp(g_actorStyleStrength.load(std::memory_order_relaxed), 0.0f, 2.0f);
		if (kActorToonExtrasEnabled && styleStrength > 0.001f && g_actor.extraValid[0])
		{
			ActorColorSum keySum, fillSum, backSum, topSum;
			void* keyTransform = nullptr;
			void* backTransform = nullptr;
			{
				std::lock_guard<std::mutex> lock(g_mutex);
				for (const Track& track : g_tracks)
				{
					if (!track.enabled || !track.resolved) continue;
					const bool isKey = track.actorRole == 1;
					const bool isRim = track.actorRole >= 2;
					if (isKey)
					{
						keySum.Add(track.color, track.intensity);
						if (!keyTransform) keyTransform = track.transform;
					}
					else if (isRim)
					{
						if (track.actorRole == 2)
						{
							backSum.Add(track.color, track.intensity);
							if (!backTransform) backTransform = track.transform;
						}
						else
						{
							topSum.Add(track.color, track.intensity);
						}
					}
					else
					{
						fillSum.Add(track.color, track.intensity);
					}
				}
			}
			Color keyColor{ 1.0f, 0.85f, 0.70f, 1.0f };
			Color fillColor{ 0.42f, 0.55f, 0.75f, 1.0f };
			Color backColor{ 0.85f, 0.75f, 1.0f, 1.0f };
			if (!keySum.Normalize(keyColor)) keyColor = Color{ 1.0f, 0.85f, 0.70f, 1.0f };
			if (!fillSum.Normalize(fillColor)) fillColor = Color{ keyColor.r * 0.5f, keyColor.g * 0.5f, keyColor.b * 0.5f, 1.0f };
			if (!backSum.Normalize(backColor)) backColor = Color{ 0.8f, 0.85f, 1.0f, 1.0f };

			float yaw = 25.0f;
			float pitch = 18.0f;
			if (keyTransform && g_api.methods.transformGetPosition)
			{
				Vec3 lightPos;
				if (ReadVec3(g_api.methods.transformGetPosition, keyTransform, lightPos))
				{
					const float dx = lightPos.x - g_actorX.load(std::memory_order_relaxed);
					const float dy = lightPos.y - g_actorY.load(std::memory_order_relaxed);
					const float dz = lightPos.z - g_actorZ.load(std::memory_order_relaxed);
					const float horizontal = std::sqrt(dx * dx + dz * dz);
					if (horizontal > 0.001f)
					{
						yaw = std::atan2(dx, dz) * kRad2Deg;
						pitch = std::atan2(dy, horizontal) * kRad2Deg;
					}
				}
			}
			yaw = std::clamp(yaw, -80.0f, 80.0f);
			pitch = std::clamp(pitch, -30.0f, 75.0f);
			float rimYaw = -yaw * 0.8f;
			float rimPitch = pitch * 0.4f;
			if (backTransform && g_api.methods.transformGetPosition)
			{
				Vec3 backPos;
				if (ReadVec3(g_api.methods.transformGetPosition, backTransform, backPos))
				{
					const float dx = backPos.x - g_actorX.load(std::memory_order_relaxed);
					const float dz = backPos.z - g_actorZ.load(std::memory_order_relaxed);
					const float horizontal = std::sqrt(dx * dx + dz * dz);
					if (horizontal > 0.001f) rimYaw = std::atan2(dx, dz) * kRad2Deg;
				}
			}
			// 预设给的色温 tint（actorLighting.color）作为乘法微调，缺省为无 tint。
			const float tintR = std::max(0.0f, g_actorColorR.load(std::memory_order_relaxed));
			const float tintG = std::max(0.0f, g_actorColorG.load(std::memory_order_relaxed));
			const float tintB = std::max(0.0f, g_actorColorB.load(std::memory_order_relaxed));
			const bool hasTint = tintR >= 0.0f || tintG >= 0.0f || tintB >= 0.0f;
			const float tr = hasTint ? tintR : 1.0f;
			const float tg = hasTint ? tintG : 1.0f;
			const float tb = hasTint ? tintB : 1.0f;
			// 【0.9.85】以游戏原生默认值为基准（item 12），同一套目标值写入所有原生参数集（item 13），
			// 保证头发/脸/身体各部位一致；附加光随环境自动放大/收敛（item 14）。
			Color baseLight{ 1.0f, 1.0f, 1.0f, 1.0f };
			Color baseShade{ 0.78f, 0.80f, 0.86f, 1.0f };
			Color baseShadeAdd{ 0.0f, 0.0f, 0.0f, 1.0f };
			Color baseRim{ 0.30f, 0.30f, 0.30f, 1.0f };
			const ActorParamSet* baseline = nullptr;
			if (!g_actor.nativeSets.empty()) baseline = &g_actor.nativeSets[0];
			else if (g_actor.classDefaultsCaptured) baseline = &g_actor.classDefaults;
			if (baseline)
			{
				if (baseline->extraValid[0]) baseLight = Color{ baseline->nativeExtra[0][0], baseline->nativeExtra[0][1], baseline->nativeExtra[0][2], 1.0f };
				if (baseline->extraValid[1]) baseShade = Color{ baseline->nativeExtra[1][0], baseline->nativeExtra[1][1], baseline->nativeExtra[1][2], 1.0f };
				if (baseline->extraValid[2]) baseShadeAdd = Color{ baseline->nativeExtra[2][0], baseline->nativeExtra[2][1], baseline->nativeExtra[2][2], 1.0f };
				if (baseline->extraValid[3]) baseRim = Color{ baseline->nativeExtra[3][0], baseline->nativeExtra[3][1], baseline->nativeExtra[3][2], 1.0f };
			}
			const float lightBoost = std::clamp(0.55f + 0.45f * styleStrength, 0.35f, 1.15f);
			const float keyMix = 0.10f;
			float light[4]{
				std::clamp((baseLight.r * (1.0f - keyMix) + keyColor.r * keyMix) * tr * lightBoost, 0.05f, 1.5f),
				std::clamp((baseLight.g * (1.0f - keyMix) + keyColor.g * keyMix) * tg * lightBoost, 0.05f, 1.5f),
				std::clamp((baseLight.b * (1.0f - keyMix) + keyColor.b * keyMix) * tb * lightBoost, 0.05f, 1.5f),
				1.0f };
			// 阴影倍率随附加光轻微提高：保留阴影内部渐变，避免平铺提亮造成的发白/断层。
			const float shadeLift = std::clamp(1.0f + 0.12f * requested * adaptive, 1.0f, 1.45f);
			float shade[4]{
				std::clamp(baseShade.r * shadeLift, 0.0f, 1.4f),
				std::clamp(baseShade.g * shadeLift, 0.0f, 1.4f),
				std::clamp(baseShade.b * shadeLift, 0.0f, 1.4f),
				1.0f };
			const float shadeAddAmt = std::clamp(requested * adaptive * 0.20f, 0.0f, 0.55f);
			float shadeAdd[4]{
				std::clamp(baseShadeAdd.r + shadeAddAmt * (0.55f + 0.45f * keyColor.r), 0.0f, 0.8f),
				std::clamp(baseShadeAdd.g + shadeAddAmt * (0.55f + 0.45f * keyColor.g), 0.0f, 0.8f),
				std::clamp(baseShadeAdd.b + shadeAddAmt * (0.58f + 0.45f * keyColor.b), 0.0f, 0.8f),
				1.0f };
			const float rimLift = std::clamp(0.35f + 0.25f * styleStrength, 0.15f, 0.9f);
			float rim[4]{
				std::clamp(baseRim.r * rimLift, 0.0f, 1.2f),
				std::clamp(baseRim.g * rimLift, 0.0f, 1.2f),
				std::clamp(baseRim.b * rimLift, 0.0f, 1.2f),
				1.0f };
			const float rimPower = std::clamp(g_actorRimPowerRequest.load(std::memory_order_relaxed), 0.1f, 16.0f);
			// 按掩码写入自建参数集；未写入的参数显式释放覆盖，交还游戏原生值。
			const float* colorTargets[4] = { light, shade, shadeAdd, rim };
			for (int index = 0; index < 4; ++index)
			{
				if ((kActorToonWriteMask >> index) & 1u)
					ActorWriteExtraColor(index, colorTargets[index][0], colorTargets[index][1], colorTargets[index][2], 1.0f);
				else if (g_actor.extraValid[index])
					ParameterSetOverride(g_actor.extra[index], false);
			}
			// 角度/轮廓锐度（4 mainLightAngle / 5 rimAngle / 6 rimPower）默认不写：
			// 改写角度会让头发各发束的明暗分区偏离原生，出现发束间的生硬过渡。
			if (!kActorAngleOverrideEnabled)
			{
				for (int index = 4; index <= 6; ++index)
					if (g_actor.extraValid[index]) ParameterSetOverride(g_actor.extra[index], false);
			}
			// 同步写入所有原生参数集（item 13：不同部位不再各用各的旧参数），同样按掩码。
			for (const ActorParamSet& native : g_actor.nativeSets)
			{
				for (int index = 0; index < 4; ++index)
				{
					if (!native.extraValid[index]) continue;
					if ((kActorToonWriteMask >> index) & 1u)
						WriteColorParam(native.extra[index], colorTargets[index]);
				}
				if (kActorAngleOverrideEnabled)
				{
					if (native.extraValid[4]) WriteVec2Param(native.extra[4], yaw, pitch);
					if (native.extraValid[5]) WriteVec2Param(native.extra[5], rimYaw, rimPitch);
					if (native.extraValid[6]) WriteFloatParam(native.extra[6], rimPower);
				}
			}
		}
		// 限频回读：确认字段是否真的写入。
		static ULONGLONG lastVerify = 0;
		const ULONGLONG now = GetTickCount64();
		if (now - lastVerify >= 3000)
		{
			lastVerify = now;
			float actual = -1.0f;
			bool actualOverride = false;
			const bool readValue = ReadField(g_actor.additive.object, g_actor.additive.value, &actual);
			const bool readOverride = ReadField(g_actor.additive.object, g_actor.additive.overrideState, &actualOverride);
			float toonColor[4]{};
			if (g_actor.extraValid[0]) ReadField(g_actor.extra[0].object, g_actor.extra[0].value, toonColor);
			float toonShade[4]{};
			if (g_actor.extraValid[1]) ReadField(g_actor.extra[1].object, g_actor.extra[1].value, toonShade);
			float toonAngle[2]{};
			if (g_actor.extraValid[4]) ReadField(g_actor.extra[4].object, g_actor.extra[4].value, toonAngle);
			int validExtras = 0;
			for (int extraIndex = 0; extraIndex < 7; ++extraIndex) if (g_actor.extraValid[extraIndex]) ++validExtras;
			Log("[LTM] actor lighting apply req=%.2f adaptive=%.2f final=%.2f actual=%.2f ov=%d wr=%d/%d extras=%d native=%d lightColor=(%.2f,%.2f,%.2f) shadeMul=(%.2f,%.2f,%.2f) angle=(%.1f,%.1f)",
				requested, adaptive, finalAdditive, actual, actualOverride ? 1 : 0, overrideWritten ? 1 : 0, valueWritten ? 1 : 0,
				validExtras, static_cast<int>(g_actor.nativeSets.size()),
				toonColor[0], toonColor[1], toonColor[2],
				toonShade[0], toonShade[1], toonShade[2], toonAngle[0], toonAngle[1]);
		}
	}

	void RestoreActorLightingNow()
	{
		if (g_actor.volumeObjects.empty()) return;
		SetActorVolumeActive(false);
		g_actor.found = false;
		PublishActorInfo(false, "已恢复原生人物打光");
	}

	// ------------------------------------------------------------- markers
	void* CreateMarker()
	{
		Methods& m = g_api.methods;
		if (!m.createPrimitive) return nullptr;
		int sphere = 0;
		void* args[]{ &sphere };
		void* go = InvokeEx(nullptr, m.createPrimitive, args).value;
		if (!go) return nullptr;
		if (m.objectSetName && g_api.stringNew)
		{
			void* text = g_api.stringNew("GakuLTM Marker");
			if (text) { void* nameArgs[]{ text }; InvokeOk(go, m.objectSetName, nameArgs); }
		}
		if (void* transform = TransformOf(go))
		{
			float scale[3]{ 0.35f, 0.35f, 0.35f };
			if (m.transformSetLocalScale) { void* scaleArgs[]{ scale }; InvokeOk(transform, m.transformSetLocalScale, scaleArgs); }
		}
		return go;
	}

	void DestroyAllMarkers()
	{
		// 标记小球只禁用、不 Destroy：Destroy 与历史 0x94099b 崩溃同族。
		for (auto& entry : g_markers)
		{
			void* marker = entry.second;
			if (marker && IsAlive(marker))
			{
				bool disabled = false;
				void* args[]{ &disabled };
				InvokeOk(marker, g_api.methods.setActive, args);
			}
		}
		for (auto& entry : g_markerHandles) UnrootHandle(entry.second);
		g_markers.clear();
		g_markerHandles.clear();
		g_markerTargets.clear();
		Log("[LTM] markers cleared (disable only)");
	}

	// 主线程每帧维护：网络锁只用于复制"灯 → transform"列表，创建/移动都在锁外。
	void MaintainMarkers()
	{
		if (g_safeMode) { if (!g_markers.empty()) DestroyAllMarkers(); return; }
		if (!g_markersEnabled.load(std::memory_order_relaxed) || g_markersClearRequest.exchange(false, std::memory_order_relaxed))
		{
			g_markersClearRequest.store(false, std::memory_order_relaxed);
			if (!g_markers.empty()) DestroyAllMarkers();
			if (!g_markersEnabled.load(std::memory_order_relaxed)) return;
		}
		std::vector<std::pair<int, void*>> targets;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			targets.reserve(g_tracks.size());
			for (const Track& track : g_tracks)
				if (track.resolved && track.transform) targets.emplace_back(track.id, track.transform);
		}
		for (const auto& target : targets)
		{
			const int id = target.first;
			void* lightTransform = target.second;
			if (!g_markers.count(id))
			{
				void* marker = CreateMarker();
				if (!marker)
				{
					g_markersEnabled.store(false, std::memory_order_relaxed);
					Log("[LTM] marker creation failed");
					DestroyAllMarkers();
					return;
				}
				g_markers[id] = marker;
				g_markerHandles[id] = RootHandle(marker);
				g_markerTargets[id] = lightTransform;
			}
			if (!IsAlive(lightTransform) || !IsAlive(g_markers[id]))
			{
				UnrootHandle(g_markerHandles[id]);
				g_markers.erase(id);
				g_markerTargets.erase(id);
				continue;
			}
			Vec3 position;
			if (!ReadVec3(g_api.methods.transformGetPosition, lightTransform, position)) continue;
			void* markerTransform = TransformOf(g_markers[id]);
			if (!markerTransform) continue;
			float values[3]{ position.x, position.y, position.z };
			void* args[]{ values };
			InvokeOk(markerTransform, g_api.methods.transformSetPosition, args);
		}
		for (auto it = g_markers.begin(); it != g_markers.end();)
		{
			bool alive = false;
			for (const auto& target : targets) if (target.first == it->first) { alive = true; break; }
			if (alive) { ++it; continue; }
			if (it->second && IsAlive(it->second))
			{
				bool disabled = false;
				void* args[]{ &disabled };
				InvokeOk(it->second, g_api.methods.setActive, args);
			}
			UnrootHandle(g_markerHandles[it->first]);
			g_markerHandles.erase(it->first);
			g_markerTargets.erase(it->first);
			it = g_markers.erase(it);
		}
	}

	// 扫描不到灯时，按场景层级找一个真实灯当模板（避免新建灯的 Layer 被相机剔除）。
	bool FindSceneTemplateLight(LightInfo& out)
	{
		Methods& m = g_api.methods;
		if (!m.getComponent || !g_api.lightTypeObject) return false;
		const std::vector<void*> objects = CollectSceneGameObjects(2500);
		for (void* go : objects)
		{
			void* typeArgs[]{ g_api.lightTypeObject };
			void* light = InvokeEx(go, m.getComponent, typeArgs).value;
			if (!light || !IsAlive(light)) continue;
			std::string name = GetName(light);
			std::string lowered = name;
			for (char& ch : lowered) ch = static_cast<char>(::tolower(static_cast<unsigned char>(ch)));
			if (lowered.find("shaft") != std::string::npos) continue;
			if (name.rfind("SOS ", 0) == 0) continue;
			LightInfo info;
			info.component = light;
			info.id = GetInstanceId(light);
			info.name = name;
			info.transform = InvokeEx(light, m.componentTransform, nullptr).value;
			if (!info.transform) continue;
			ReadInt(m.lightGetType, light, info.type);
			if (info.type == 1) continue;
			TryReadBool(m.behaviourGetEnabled, light, info.enabled);
			ReadFloat(m.lightGetIntensity, light, info.intensity);
			if (!info.enabled || !(info.intensity > 0.01f)) continue;
			ReadFloat(m.lightGetRange, light, info.range);
			ReadFloat(m.lightGetSpotAngle, light, info.angle);
			ReadColor(m.lightGetColor, light, info.color);
			ReadVec3(m.transformGetPosition, info.transform, info.position);
			ReadVec3(m.transformGetEuler, info.transform, info.euler);
			out = std::move(info);
			return true;
		}
		return false;
	}

	// 场景层级找不到模板时的最后手段：一次 FindObjectsOfType(Light) 取一个真实灯。
	bool FindTemplateByFindAll(LightInfo& out)
	{
		if (!g_api.methods.findAll || !g_api.lightTypeObject || !g_api.arrayLength) return false;
		const bool includeInactive = false;
		using FindAllFn = void* (*)(void*, bool);
		void* array = reinterpret_cast<FindAllFn>(*reinterpret_cast<void**>(g_api.methods.findAll))(
			g_api.lightTypeObject, includeInactive);
		if (!array) return false;
		ScopedRoot arrayRoot(array);
		const uintptr_t count = g_api.arrayLength(array);
		if (count == 0 || count > 4096) return false;
		void** items = reinterpret_cast<void**>(static_cast<char*>(array) + 0x20);
		for (uintptr_t index = 0; index < count && index < 512; ++index)
		{
			void* light = items[index];
			if (!light || !IsAlive(light)) continue;
			ScopedRoot lightRoot(light);
			std::string name = GetName(light);
			std::string lowered = name;
			for (char& ch : lowered) ch = static_cast<char>(::tolower(static_cast<unsigned char>(ch)));
			if (lowered.find("shaft") != std::string::npos) continue;
			if (name.rfind("SOS ", 0) == 0) continue;
			LightInfo info;
			info.component = light;
			info.id = GetInstanceId(light);
			info.name = name;
			info.transform = InvokeEx(light, g_api.methods.componentTransform, nullptr).value;
			if (!info.transform || !IsAlive(info.transform)) continue;
			ReadInt(g_api.methods.lightGetType, light, info.type);
			if (info.type == 1) continue;
			TryReadBool(g_api.methods.behaviourGetEnabled, light, info.enabled);
			if (!info.enabled) continue;
			ReadFloat(g_api.methods.lightGetIntensity, light, info.intensity);
			if (!(info.intensity > 0.01f)) continue;
			ReadFloat(g_api.methods.lightGetRange, light, info.range);
			ReadFloat(g_api.methods.lightGetSpotAngle, light, info.angle);
			ReadColor(g_api.methods.lightGetColor, light, info.color);
			ReadVec3(g_api.methods.transformGetPosition, info.transform, info.position);
			ReadVec3(g_api.methods.transformGetEuler, info.transform, info.euler);
			out = std::move(info);
			return true;
		}
		return false;
	}

	struct SyntheticBeam
	{
		void* object = nullptr;
		void* renderer = nullptr;
		void* material = nullptr;
		bool templateCloned = false;
	};

	// 创建“合成光柱”视觉：圆柱体 + 半透明 Unlit 材质（用于没有体积光模板的场景）。
	// 只用于“取发光材质”的搜索：忽略模板名标记，专门找带自发光/灯带材质的物体。
	void* FindBeamMaterialSource()
	{
		const std::vector<void*> objects = CollectSceneGameObjects(3000);
		const char* keywords[] = { "emi", "neon", "led", "glow", "lamp", "beam", "shaft", "light" };
		for (void* object : objects)
		{
			if (!object || !IsAlive(object)) continue;
			const std::string objectName = GetName(object);
			if (objectName.empty() || objectName.rfind("SOS", 0) == 0) continue;
			std::string lowered;
			lowered.reserve(objectName.size());
			for (char ch : objectName) lowered.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(ch))));
			bool matched = false;
			for (const char* keyword : keywords)
				if (lowered.find(keyword) != std::string::npos) { matched = true; break; }
			if (!matched) continue;
			void* renderer = GetComponentDirect(object, g_api.rendererTypeObject);
			if (!renderer) continue;
			return object;
		}
		return nullptr;
	}

	// 在场景里找一条“发光灯带”类物体作为光柱视觉模板（比自建圆柱更接近游戏里的光柱）。
	void* FindBeamVisualTemplate()
	{
		static int searches = 0;
		++searches;
		const std::vector<void*> objects = CollectSceneGameObjects(3000);
		std::string preferredName;
		{ preferredName = g_beamTemplateName; }
		if (preferredName == "__cylinder__" || preferredName == "__front__") return nullptr; // 强制使用自建圆柱体
		if (!preferredName.empty())
		{
			for (void* object : objects)
			{
				if (!object || !IsAlive(object)) continue;
				const std::string objectName = GetName(object);
				if (objectName.empty()) continue;
				if (objectName == preferredName || objectName.find(preferredName) != std::string::npos)
				{
					if (!GetComponentDirect(object, g_api.rendererTypeObject)) continue;
					Log("[LTM] beam visual template by name='%s'", objectName.c_str());
					return object;
				}
			}
		}
		const char* keywords[] = { "beam", "shaft", "volumetric", "neon", "glow", "lamp", "tube", "strip", "light" };
		for (void* object : objects)
		{
			if (!object || !IsAlive(object)) continue;
			const std::string objectName = GetName(object);
			if (objectName.empty() || objectName.rfind("SOS", 0) == 0) continue;
			std::string lowered;
			lowered.reserve(objectName.size());
			for (char ch : objectName) lowered.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(ch))));
			bool matched = false;
			for (const char* keyword : keywords)
				if (lowered.find(keyword) != std::string::npos) { matched = true; break; }
			if (!matched) continue;
			if (!GetComponentDirect(object, g_api.rendererTypeObject)) continue;
			if (searches <= 2) Log("[LTM] beam visual template candidate='%s'", objectName.c_str());
			return object;
		}
		if (searches <= 2) Log("[LTM] beam visual template not found (objects=%zu)", objects.size());
		return nullptr;
	}

	void* SystemArrayNew(void* elementClass, size_t count)
	{
		if (!g_api.arrayNew || !elementClass) return nullptr;
		return reinterpret_cast<FnArrayNew>(g_api.arrayNew)(elementClass, count);
	}

	void* ArrayDataPtr(void* array)
	{
		return array ? reinterpret_cast<char*>(array) + 0x20 : nullptr;
	}

	// 生成“光束渐变”贴图：中间亮、两端和左右边缘柔和淡出。
	void* BeamSoftTexture()
	{
		static void* cached = nullptr;
		if (cached) return cached;
		Methods& m = g_api.methods;
		if (!g_api.texture2DClass || !m.textureCtor || !m.textureSetPixels || !m.textureApply ||
			!g_api.colorClass || !g_api.objectNew) return nullptr;
		const int width = 64;
		const int height = 128;
		void* texture = g_api.objectNew(g_api.texture2DClass);
		if (!texture) return nullptr;
		int args[2]{ width, height };
		void* ctorArgs[]{ &args[0], &args[1] };
		if (!InvokeEx(texture, m.textureCtor, ctorArgs).ok) return nullptr;
		void* colors = SystemArrayNew(g_api.colorClass, static_cast<size_t>(width) * height);
		if (!colors) return nullptr;
		float* data = static_cast<float*>(ArrayDataPtr(colors));
		if (!data) return nullptr;
		for (int y = 0; y < height; ++y)
		{
			const float v = static_cast<float>(y) / static_cast<float>(height - 1);
			const float vertical = powf(sinf(v * 3.14159265f), 1.4f);
			for (int x = 0; x < width; ++x)
			{
				const float u = static_cast<float>(x) / static_cast<float>(width - 1);
				const float horizontal = powf(1.0f - fabsf(u * 2.0f - 1.0f), 2.2f);
				const float alpha = std::clamp(vertical * horizontal * 1.0f, 0.0f, 1.0f);
				const size_t index = (static_cast<size_t>(y) * width + x) * 4;
				data[index + 0] = 1.0f;
				data[index + 1] = 1.0f;
				data[index + 2] = 1.0f;
				data[index + 3] = alpha;
			}
		}
		void* pixelArgs[]{ colors };
		if (!InvokeEx(texture, m.textureSetPixels, pixelArgs).ok) return nullptr;
		InvokeEx(texture, m.textureApply, nullptr);
		cached = texture;
		return cached;
	}

	// 两片交叉的竖直面片（十字面片），比圆柱更像柔和的体积光。
	void* BeamCrossQuadMesh()
	{
		static void* cached = nullptr;
		if (cached) return cached;
		Methods& m = g_api.methods;
		if (!g_api.meshClass || !m.meshSetVertices || !m.meshSetUV || !m.meshSetTriangles ||
			!g_api.vector3Class || !g_api.vector2Class || !g_api.colorClass || !g_api.meshFilterTypeObject) return nullptr;
		void* mesh = g_api.objectNew(g_api.meshClass);
		if (!mesh) { Log("[LTM] beam mesh objectNew failed class=%p", g_api.meshClass); return nullptr; }
		void* vertices = SystemArrayNew(g_api.vector3Class, 8);
		void* uvs = SystemArrayNew(g_api.vector2Class, 8);
		void* triangles = SystemArrayNew(g_api.int32Class, 24);
		if (!vertices || !uvs || !triangles)
		{
			Log("[LTM] beam mesh arrays failed v=%p uv=%p tri=%p int32=%p v3=%p v2=%p", vertices, uvs, triangles, g_api.int32Class, g_api.vector3Class, g_api.vector2Class);
			return nullptr;
		}
		float* vertexData = static_cast<float*>(ArrayDataPtr(vertices));
		float* uvData = static_cast<float*>(ArrayDataPtr(uvs));
		int* triangleData = static_cast<int*>(ArrayDataPtr(triangles));
		float verticesA[12]{ -0.5f, -1.0f, 0.0f, 0.5f, -1.0f, 0.0f, 0.5f, 1.0f, 0.0f, -0.5f, 1.0f, 0.0f };
		float verticesB[12]{ 0.0f, -1.0f, -0.5f, 0.0f, -1.0f, 0.5f, 0.0f, 1.0f, 0.5f, 0.0f, 1.0f, -0.5f };
		for (int i = 0; i < 12; ++i) { vertexData[i] = verticesA[i]; vertexData[12 + i] = verticesB[i]; }
		const float uv[16]{ 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1 };
		for (int i = 0; i < 16; ++i) uvData[i] = uv[i];
		int tri[24]{ 0, 3, 2, 0, 2, 1, 4, 7, 6, 4, 6, 5, 2, 3, 0, 1, 2, 0, 6, 7, 4, 5, 6, 4 };
		for (int i = 0; i < 24; ++i) triangleData[i] = tri[i];
		void* vertexArgs[]{ vertices };
		void* uvArgs[]{ uvs };
		void* triangleArgs[]{ triangles };
		const bool vertOk = InvokeEx(mesh, m.meshSetVertices, vertexArgs).ok;
		const bool uvOk = vertOk && InvokeEx(mesh, m.meshSetUV, uvArgs).ok;
		const bool triOk = uvOk && InvokeEx(mesh, m.meshSetTriangles, triangleArgs).ok;
		if (!vertOk || !uvOk || !triOk)
		{
			Log("[LTM] beam mesh setter failed mesh=%p vert=%d uv=%d tri=%d", mesh, vertOk ? 1 : 0, uvOk ? 1 : 0, triOk ? 1 : 0);
			return nullptr;
		}
		cached = mesh;
		return cached;
	}

	// 柔和光束材质（透明混合 + 渐变贴图）。
	void* BeamSoftMaterial(void* texture)
	{
		static void* material = nullptr;
		if (material) return material;
		Methods& m = g_api.methods;
		if (!g_api.materialClass || !g_api.shaderClass || !m.materialCtor || !m.shaderFind || !g_api.objectNew) return nullptr;
		const char* candidates[] = { "Sprites/Default", "Legacy Shaders/Particles/Alpha Blended",
			"Particles/Standard Unlit", "Universal Render Pipeline/Unlit" };
		void* shader = nullptr;
		for (const char* candidate : candidates)
		{
			if (!g_api.stringNew) break;
			void* text = g_api.stringNew(candidate);
			if (!text) continue;
			void* args[]{ text };
			const Invocation found = InvokeEx(nullptr, m.shaderFind, args);
			if (found.ok && found.value) { shader = found.value; break; }
		}
		if (!shader) return nullptr;
		void* created = g_api.objectNew(g_api.materialClass);
		if (!created) return nullptr;
		void* ctorArgs[]{ shader };
		if (!InvokeEx(created, m.materialCtor, ctorArgs).ok) return nullptr;
		if (texture)
		{
			if (g_api.stringNew && m.materialSetTexture)
			{
				void* mainTexName = g_api.stringNew("_MainTex");
				if (mainTexName) { void* args[]{ mainTexName, texture }; InvokeEx(created, m.materialSetTexture, args); }
			}
			else if (m.materialSetMainTexture)
			{
				void* args[]{ texture };
				InvokeEx(created, m.materialSetMainTexture, args);
			}
		}
		material = created;
		Log("[LTM] beam soft material created shader=%p texture=%p", shader, texture);
		return material;
	}

	SyntheticBeam CreateSyntheticBeamVisual(const char* name)
	{
		SyntheticBeam beam;
		Methods& m = g_api.methods;
		if (!m.createPrimitive || !g_api.gameObjectClass || !g_api.lightTypeObject) return beam;
		int primitiveType = 2; // Cylinder
		void* primitiveArgs[]{ &primitiveType };
		void* go = InvokeEx(nullptr, m.createPrimitive, primitiveArgs).value;
		if (!go) return beam;
		if (g_api.stringNew && m.objectSetName)
		{
			void* text = g_api.stringNew(name);
			if (text) { void* args[]{ text }; InvokeOk(go, m.objectSetName, args); }
		}
		using AddTypeFn = void* (*)(void*, void*);
		void* light = m.addComponent
			? reinterpret_cast<AddTypeFn>(*reinterpret_cast<void**>(m.addComponent))(go, g_api.lightTypeObject)
			: nullptr;
		if (!light) { DestroyGameObject(go); return beam; }
		if (m.behaviourSetEnabled) { bool off = false; void* args[]{ &off }; InvokeOk(light, m.behaviourSetEnabled, args); }
		void* renderer = GetComponentDirect(go, g_api.rendererTypeObject);
		if (!renderer) { DestroyGameObject(go); return beam; }
		// 纯色 Unlit 材质：不依赖场景光照，细长亮条即视作光柱。
		void* material = nullptr;
		if (g_api.stringNew && m.shaderFind && m.materialCtor && g_api.materialClass && g_api.objectNew)
		{
			const char* candidates[] = { "Legacy Shaders/Particles/Additive", "Particles/Additive",
				"Particles/Standard Unlit", "Sprites/Default", "Unlit/Color" };
			void* shader = nullptr;
			for (const char* candidate : candidates)
			{
				void* text = g_api.stringNew(candidate);
				if (!text) continue;
				void* args[]{ text };
				const Invocation found = InvokeEx(nullptr, m.shaderFind, args);
				if (found.ok && found.value) { shader = found.value; break; }
			}
			if (shader)
			{
				void* created = g_api.objectNew(g_api.materialClass);
				if (created)
				{
					void* ctorArgs[]{ shader };
					if (InvokeEx(created, m.materialCtor, ctorArgs).ok)
					{
						material = created;
						if (m.rendererSetSharedMaterial) { void* args[]{ created }; InvokeEx(renderer, m.rendererSetSharedMaterial, args); }
					}
				}
			}
		}
		if (!material) { DestroyGameObject(go); return beam; }
		if (m.rendererSetEnabled) { bool on = true; void* args[]{ &on }; InvokeEx(renderer, m.rendererSetEnabled, args); }
		if (m.setActive) { bool active = true; void* args[]{ &active }; InvokeOk(go, m.setActive, args); }
		if (m.goSetLayer)
		{
			int layer = g_actorLayer.load(std::memory_order_relaxed);
			if (layer < 0) layer = 0;
			void* args[]{ &layer };
			InvokeEx(go, m.goSetLayer, args);
		}
		beam.object = go;
		beam.renderer = renderer;
		beam.material = material;
		beam.templateCloned = true;
		Log("[LTM] beam unlit cylinder created name=%s go=%p renderer=%p material=%p", name, go, renderer, material);
		return beam;
	}

	Quat QuatFromAxisAngle(const Vec3& axis, float radians)
	{
		const float half = radians * 0.5f;
		const float s = sinf(half);
		return Quat{ axis.x * s, axis.y * s, axis.z * s, cosf(half) };
	}

	Quat QuatMultiply(const Quat& a, const Quat& b)
	{
		return Quat{
			a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
			a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
			a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
			a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
	}

	// 曲库节拍：GakuMotion 曲目 info.json 的可选字段，语义与上游 GkTrackTiming.hpp
	// 一致（source = max(0, (performance - offset) * speed)）。
	struct LibraryTempo
	{
		bool valid = false;
		float bpm = 0.0f;                // 30–300
		float beatOffsetSeconds = 0.0f;  // 第零拍在源音频中的位置
		float audioSpeed = 1.0f;         // track_timing.audio.speed
		float audioOffsetSeconds = 0.0f; // track_timing.audio.offset_seconds
		std::string source;
	};

	// 只解析文本，不碰 Unity 也不读盘；任一字段非法就整份判为无效，
	// 避免用可疑拍点去驱动灯光。
	bool ParseLibraryTempo(const std::string& text, const std::string& source, LibraryTempo& out)
	{
		// 失败时输出保持为空值（只带来源），调用方不会残留上一次的拍点。
		out = LibraryTempo{};
		out.source = source;
		Json info;
		if (!ParseJson(text, info) || info.kind != Json::Object) return false;
		LibraryTempo parsed;
		parsed.source = source;
		const Json* bpm = info.Get("bpm");
		if (!bpm || bpm->kind != Json::Number || !std::isfinite(bpm->number) ||
			bpm->number < 30.0 || bpm->number > 300.0) return false;
		parsed.bpm = static_cast<float>(bpm->number);
		if (const Json* offset = info.Get("beat_offset_seconds"))
		{
			if (offset->kind != Json::Number || !std::isfinite(offset->number) ||
				std::fabs(offset->number) > 86400.0) return false;
			parsed.beatOffsetSeconds = static_cast<float>(offset->number);
		}
		if (const Json* root = info.Get("track_timing"))
		{
			if (root->kind != Json::Object) return false;
			if (const Json* audio = root->Get("audio"))
			{
				if (audio->kind != Json::Object) return false;
				if (const Json* speed = audio->Get("speed"))
				{
					if (speed->kind != Json::Number || !std::isfinite(speed->number) || speed->number < 0.0) return false;
					parsed.audioSpeed = static_cast<float>(speed->number);
				}
				if (const Json* offset = audio->Get("offset_seconds"))
				{
					if (offset->kind != Json::Number || !std::isfinite(offset->number)) return false;
					parsed.audioOffsetSeconds = static_cast<float>(offset->number);
				}
			}
		}
		parsed.valid = true;
		out = parsed;
		return true;
	}

	// 演出时间 -> 节拍数。开场前的部分固定在第 0 拍，speed=0 时同样冻结。
	double LibraryBeatsAt(const LibraryTempo& tempo, double performanceSeconds)
	{
		if (!tempo.valid || !std::isfinite(performanceSeconds)) return 0.0;
		const double source = (performanceSeconds - tempo.audioOffsetSeconds) * tempo.audioSpeed;
		if (source <= 0.0) return 0.0;
		return (source - tempo.beatOffsetSeconds) * tempo.bpm / 60.0;
	}

	LibraryTempo g_libraryTempo; // 当前曲目的曲库节拍，需持有 g_mutex

	bool ReadSmallTextFile(const std::wstring& path, std::string& out)
	{
		FILE* file = _wfopen(path.c_str(), L"rb");
		if (!file) return false;
		fseek(file, 0, SEEK_END);
		const long size = ftell(file);
		if (size <= 0 || size > 1024 * 1024) { fclose(file); return false; }
		fseek(file, 0, SEEK_SET);
		out.assign(static_cast<size_t>(size), '\0');
		const size_t read = fread(out.data(), 1, out.size(), file);
		fclose(file);
		out.resize(read);
		return read == static_cast<size_t>(size);
	}

	// 曲目切换时读一次同目录的 info.json；只在 Unity 主线程调用。
	void RefreshLibraryTempo(const char* audioFilePath)
	{
		static std::string lastPath;
		const std::string path = audioFilePath ? audioFilePath : std::string();
		if (path == lastPath) return;
		lastPath = path;
		LibraryTempo tempo;
		if (!path.empty())
		{
			std::string infoPath = path;
			const size_t slash = infoPath.find_last_of("/\\");
			infoPath.resize(slash == std::string::npos ? 0 : slash + 1);
			infoPath += "info.json";
			std::string body;
			if (ReadSmallTextFile(WideFromUtf8(infoPath), body) &&
				ParseLibraryTempo(body, infoPath, tempo))
				Log("[LTM] library tempo bpm=%.2f beatOffset=%.3f speed=%.2f audioOffset=%.3f",
					tempo.bpm, tempo.beatOffsetSeconds, tempo.audioSpeed, tempo.audioOffsetSeconds);
			else
				Log("[LTM] library tempo unavailable: %s", infoPath.c_str());
		}
		std::lock_guard<std::mutex> lock(g_mutex);
		g_libraryTempo = tempo;
	}

	// 与 GakuMotion 舞台灯光采样同一形状：四拍一个呼吸周期，余弦形，
	// 亮度在 0.4–1.0 之间，永不归零，因此不会出现“每拍熄一下”的频闪。
	float BeamBreathAtBeats(double beats)
	{
		if (!std::isfinite(beats)) beats = 0.0;
		const double cycle = beats / 4.0;
		const double phase = cycle - std::floor(cycle);
		return static_cast<float>(0.7 + 0.3 * std::cos(phase * 6.283185307179586));
	}

	// 没有曲库节拍时的回退：按秒与 BPM 直接算拍数。
	float BeamBreath(double seconds, float bpm)
	{
		if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
		const double rate = (std::isfinite(bpm) && bpm > 1.0f)
			? static_cast<double>(bpm) / 60.0 : 128.0 / 60.0;
		return BeamBreathAtBeats(seconds * rate);
	}

	// 把 0.4–1.0 的呼吸映射回 0–1，供既有的宽度/透明度曲线使用。
	float BeamPulse01(float breath)
	{
		return std::clamp((breath - 0.4f) / 0.6f, 0.0f, 1.0f);
	}

	// std::clamp(NaN, low, high) 仍返回 NaN，这里统一把非有限值换成默认值。
	float ClampBeamParam(float value, float low, float high, float fallback)
	{
		return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
	}

	void UpdateSyntheticBeamVisual(Track& track, const Color& color, float intensity, bool enabled, float pulse)
	{
		if (!track.beamSynthetic || !track.beamObject) return;
		Methods& m = g_api.methods;
		const float widthScale = g_beamWidthScale.load(std::memory_order_relaxed);
		const float widthPulse = 1.0f + 0.22f * pulse;
		if (track.transform && IsAlive(track.transform) && m.transformSetLocalScale && track.beamHalfLength > 0.0f)
		{
			float scale[3]{ track.beamRadius * widthScale * widthPulse, track.beamHalfLength, track.beamRadius * widthScale * widthPulse };
			void* scaleArgs[]{ scale };
			InvokeOk(track.transform, m.transformSetLocalScale, scaleArgs);
		}
		const float alphaScale = g_beamAlphaScale.load(std::memory_order_relaxed);
		const float alpha = std::clamp(intensity / kMaxBeamIntensity * 0.9f, 0.25f, 0.95f) * alphaScale * (0.75f + 0.5f * pulse);
		const bool colorChanged = fabsf(alpha - track.lastBeamAlpha) > 0.01f ||
			fabsf(color.r - track.lastBeamColor.r) > 0.01f ||
			fabsf(color.g - track.lastBeamColor.g) > 0.01f ||
			fabsf(color.b - track.lastBeamColor.b) > 0.01f;
		if (colorChanged && track.beamMaterial && g_api.methods.materialSetColor && IsAlive(track.beamMaterial))
		{
			// 属性名只创建一次，避免每帧 stringNew 造成 GC 卡顿。
			static void* colorProperty = nullptr;
			static void* tintProperty = nullptr;
			if (!colorProperty && g_api.stringNew) colorProperty = g_api.stringNew("_Color");
			if (!tintProperty && g_api.stringNew) tintProperty = g_api.stringNew("_TintColor");
			float rgba[4]{ std::clamp(color.r, 0.0f, 1.0f), std::clamp(color.g, 0.0f, 1.0f), std::clamp(color.b, 0.0f, 1.0f), 1.0f };
			float rgb[4]{ std::clamp(color.r, 0.0f, 1.0f), std::clamp(color.g, 0.0f, 1.0f), std::clamp(color.b, 0.0f, 1.0f), 1.0f };
			if (colorProperty) { void* args[]{ colorProperty, rgb }; InvokeEx(track.beamMaterial, g_api.methods.materialSetColor, args); }
			if (tintProperty) { void* args[]{ tintProperty, rgb }; InvokeEx(track.beamMaterial, g_api.methods.materialSetColor, args); }
			track.lastBeamColor = color;
			track.lastBeamAlpha = alpha;
		}
		if (m.setActive && IsAlive(track.beamObject) && track.lastBeamEnabled != enabled)
		{
			void* args[]{ &enabled };
			InvokeOk(track.beamObject, m.setActive, args);
			track.lastBeamEnabled = enabled;
		}
	}

	float ResolveCreateIntensity(float intensity)
	{
		return std::isfinite(intensity) && intensity >= 0.0f ? intensity : 0.0f;
	}

	int CreateLight(const CreateRequest& request, LightInfo* outInfo = nullptr)
	{
		Methods& m = g_api.methods;
		// 优先克隆场景中的真实灯；若 Instantiate API 不可用，则允许走后面的
		// GameObject + Light 创建兜底（需要完整 AddComponent/URP API）。
		if (!g_api.stringNew || !m.getComponent || !g_api.lightTypeObject) return 0;
		void* lightOverride = nullptr;
		void* goOverride = nullptr;
		int templateId = 0;
		std::string templateName;
		bool reused = false;
		const LightInfo* reusedInfo = nullptr;
		// 切换预设时优先复用同名自建灯：避免 Destroy 触发的崩溃，也不再受 12 灯上限影响。
		if (!request.name.empty())
		{
			for (const LightInfo& existing : g_lights)
			{
				if (!g_createdIds.count(existing.id)) continue;
				if (existing.name != request.name) continue;
				if (!existing.component || !IsAlive(existing.component)) continue;
				lightOverride = existing.component;
				goOverride = GetGameObject(existing.component);
				templateId = existing.id;
				templateName = existing.name;
				reused = true;
				reusedInfo = &existing;
				Log("[LTM] reuse created light %s id=%d", existing.name.c_str(), existing.id);
				break;
			}
		}

		// 若新预设的灯名与旧预设不同，复用上一组已禁用的自建灯。
		// 这样从 12 灯舞台切到另一组灯名时，不会被历史 g_createdIds 占满上限。
		if (!reused)
		{
			for (const LightInfo& existing : g_lights)
			{
				if (!IsUnreservedLightLocked(existing)) continue;
				if (!existing.component || !IsAlive(existing.component)) continue;
				lightOverride = existing.component;
				goOverride = GetGameObject(existing.component);
				templateId = existing.id;
				templateName = existing.name;
				reused = true;
				reusedInfo = &existing;
				Log("[LTM] reuse disabled created light old=%s new=%s id=%d",
					existing.name.c_str(), request.name.c_str(), existing.id);
				break;
			}
		}
		// 干净自建灯模式：不克隆舞台灯（避免复制舞台光束/设备灯导致过曝），
		// 直接走后面的 GameObject + Light 新建路径。
		const bool cleanMode = g_cleanLightMode.load(std::memory_order_relaxed);
		const bool beamTrack = request.kind == "beam";
		const bool beamsAllowed = g_beamsAllowed.load(std::memory_order_relaxed);
		if (!reused && cleanMode && beamTrack && !beamsAllowed)
		{
			Log("[LTM] clean mode: skip beam %s", request.name.c_str());
			return 0;
		}
		// clean 模式下只有显式允许的光柱才走克隆模板，其余灯保持干净新建。
		const bool allowTemplateClone = !cleanMode || (beamTrack && beamsAllowed);
		// 合成光柱：beam 轨道不依赖场景模板，直接用圆柱体+半透明材质生成。
		SyntheticBeam syntheticBeam;
		bool syntheticPrepared = false;
		if (!reused && request.kind == "beam")
		{
			if (!g_beamsAllowed.load(std::memory_order_relaxed))
			{
				Log("[LTM] clean mode: skip beam %s", request.name.c_str());
				return 0;
			}
			if (!m.createPrimitive || !g_api.gameObjectClass || !g_api.lightTypeObject)
			{
				Log("[LTM] synthetic beam unavailable %s", request.name.c_str());
				return 0;
			}
			syntheticBeam = CreateSyntheticBeamVisual(request.name.c_str());
			if (!syntheticBeam.object) { Log("[LTM] synthetic beam create failed %s", request.name.c_str()); return 0; }
			lightOverride = GetComponentDirect(syntheticBeam.object, g_api.lightTypeObject);
			goOverride = syntheticBeam.object;
			syntheticPrepared = lightOverride != nullptr;
			if (!syntheticPrepared) { DestroyGameObject(syntheticBeam.object); return 0; }
			Log("[LTM] synthetic beam prepared %s", request.name.c_str());
		}
		void* templateGo = nullptr;
		const LightInfo* best = nullptr;
		int bestScore = -1000;
		bool beamTemplateMissing = false;
		if (!reused && !syntheticPrepared && allowTemplateClone && request.kind == "beam")
		{
			for (const LightInfo& light : g_lights)
			{
				if (!light.component || !IsAlive(light.component) || light.type == 1) continue;
				std::string lowered = light.name;
				for (char& ch : lowered) ch = static_cast<char>(::tolower(static_cast<unsigned char>(ch)));
				if (lowered.find("beam") != std::string::npos || lowered.find("volumetric") != std::string::npos)
				{
					best = &light;
					bestScore = 1000;
					break;
				}
			}
			if (!best) beamTemplateMissing = true;
		}
		if (!reused && beamTemplateMissing)
		{
			Log("[LTM] beam template missing, skip %s", request.name.c_str());
			return 0;
		}
		if (!reused && !syntheticPrepared && allowTemplateClone) for (const LightInfo& light : g_lights)
		{
			if (best) break;
			if (request.templateId && light.id != request.templateId) continue;
			if (!light.component || !IsAlive(light.component)) continue;
			if (light.type == 1) continue; // 方向光不能当模板
			std::string lowered = light.name;
			for (char& ch : lowered) ch = static_cast<char>(::tolower(static_cast<unsigned char>(ch)));
			int score = 0;
			if (lowered.find("point light") != std::string::npos || lowered.find("spot light") != std::string::npos) score += 4;
			// 带 LightShaft 组件的灯克隆后容易出问题，直接排除
			if (lowered.find("shaft") != std::string::npos) score -= 20;
			if (lowered.find("equip_") != std::string::npos) score -= 2;
			if (light.enabled) score += 4;
			if (light.intensity > 0.01f) score += 4;
			const int wantType = request.point ? 2 : 0;
			if (light.type == wantType) score += 3;
			// 光柱/体积光模板常带脚本，克隆后容易抢灯光控制；优先普通灯
			if (lowered.find("beam") != std::string::npos || lowered.find("volumetric") != std::string::npos) score -= 6;
			if (score > bestScore) { bestScore = score; best = &light; }
		}
		if (best)
		{
			templateGo = GetGameObject(best->component);
			templateId = best->id;
			templateName = best->name;
		}
		if (!reused && !syntheticPrepared && allowTemplateClone && !templateGo)
		{
			LightInfo sceneTemplate;
			if (FindSceneTemplateLight(sceneTemplate) && sceneTemplate.component)
			{
				templateGo = GetGameObject(sceneTemplate.component);
				templateId = sceneTemplate.id;
				templateName = sceneTemplate.name;
				g_lights.push_back(std::move(sceneTemplate));
				Log("[LTM] template light from scene: %s", templateName.c_str());
			}
		}
		if (!reused && !syntheticPrepared && allowTemplateClone && !templateGo)
		{
			LightInfo fallbackTemplate;
			if (FindTemplateByFindAll(fallbackTemplate) && fallbackTemplate.component)
			{
				templateGo = GetGameObject(fallbackTemplate.component);
				templateId = fallbackTemplate.id;
				templateName = fallbackTemplate.name;
				g_lights.push_back(std::move(fallbackTemplate));
				Log("[LTM] template light from findAll: %s", templateName.c_str());
			}
		}
		if (!reused && !syntheticPrepared && !m.instantiate)
		{
			templateGo = nullptr;
			templateId = 0;
			templateName.clear();
		}
		if (!reused && !syntheticPrepared && !templateGo)
		{
			// 两种方式并存：完全没有模板时新建，但补上 URP 附加灯组件并继承真实灯的 Layer，
			// 否则会被相机剔除或写属性时崩溃。
			if (!g_api.objectNew || !m.goCtor || !m.addComponent || !g_api.lightTypeObject || !g_api.gameObjectClass)
			{
				Log("[LTM] create failed: no template and no create API");
				return 0;
			}
			void* freshName = g_api.stringNew ? g_api.stringNew(request.name.c_str()) : nullptr;
			void* freshGo = g_api.objectNew(g_api.gameObjectClass);
			if (!freshGo) return 0;
			if (freshName)
			{
				void* ctorArgs[]{ freshName };
				const Invocation ctorResult = InvokeEx(freshGo, m.goCtor, ctorArgs);
				if (!ctorResult.ok) Log("[LTM] create fresh light GameObject ctor failed");
			}
			using AddFn = void* (*)(void*, void*);
			void* freshLight = m.addComponent
				? reinterpret_cast<AddFn>(*reinterpret_cast<void**>(m.addComponent))(freshGo, g_api.lightTypeObject)
				: nullptr;
			if (!freshLight) { Log("[LTM] create failed: AddComponent(Light)"); DestroyGameObject(freshGo); return 0; }
			int urpAdded = 0;
			if (g_api.urpLightTypeObject)
			{
				using AddUrpFn = void* (*)(void*, void*);
				void* urpComponent = m.addComponent
					? reinterpret_cast<AddUrpFn>(*reinterpret_cast<void**>(m.addComponent))(freshGo, g_api.urpLightTypeObject)
					: nullptr;
				urpAdded = urpComponent ? 1 : 0;
			}
			if (m.goGetLayer && m.goSetLayer)
			{
				for (const LightInfo& reference : g_lights)
				{
					if (!reference.component || !IsAlive(reference.component)) continue;
					void* referenceGo = GetGameObject(reference.component);
					if (!referenceGo) continue;
					const Invocation layerResult = InvokeEx(referenceGo, m.goGetLayer, nullptr);
					if (layerResult.ok && layerResult.value && g_api.unbox)
					{
						const int layer = *static_cast<const int*>(g_api.unbox(layerResult.value));
						void* layerArgs[]{ const_cast<int*>(&layer) };
						InvokeEx(freshGo, m.goSetLayer, layerArgs);
					}
					break;
				}
			}
			lightOverride = freshLight;
			goOverride = freshGo;
			Log("[LTM] create fresh light %s urp=%d", request.name.c_str(), urpAdded);
		}
		Log("[LTM] create begin %s template=%d(%s)", request.name.c_str(), templateId, templateName.c_str());
		void* clone = goOverride;
		if (!clone && m.instantiate && templateGo)
		{
			void* instantiateArgs[]{ templateGo };
			const Invocation instantiated = InvokeEx(nullptr, m.instantiate, instantiateArgs);
			clone = instantiated.ok ? instantiated.value : nullptr;
		}
		Log("[LTM] create clone=%p", clone);
		if (!clone)
		{
			Log("[LTM] create failed: Instantiate returned null (template=%d)", templateId);
			return 0;
		}
		if (g_api.stringNew && m.objectSetName)
		{
			void* text = g_api.stringNew(request.name.c_str());
			if (text) { void* nameArgs[]{ text }; InvokeOk(clone, m.objectSetName, nameArgs); }
		}
		void* light = lightOverride;
		if (!light)
		{
			light = GetComponentDirect(clone, g_api.lightTypeObject);
		}
		if (!clone) clone = goOverride;
		Log("[LTM] create light component=%p", light);
		if (!light)
		{
			Log("[LTM] create failed: clone has no Light");
			DestroyGameObject(clone);
			return 0;
		}
		const int type = request.point ? 2 : 0;
		float color[4]{ request.color.r, request.color.g, request.color.b, 1.0f };
		float intensity = ResolveCreateIntensity(request.intensity);
		float range = request.range;
		float angle = request.angle;
		if (!(range > 0.01f)) range = 22.0f;
		if (!(angle > 1.0f)) angle = 55.0f;
		int shadows = 0;
		int templateType = type;
		ReadInt(m.lightGetType, light, templateType);
		if (templateType != type && m.lightSetType) { int value = type; void* args[]{ &value }; InvokeOk(light, m.lightSetType, args); }
		if (!syntheticPrepared)
		{
			if (m.lightSetColor) { void* args[]{ color }; InvokeOk(light, m.lightSetColor, args); }
			if (m.lightSetIntensity) { void* args[]{ &intensity }; InvokeOk(light, m.lightSetIntensity, args); }
			if (m.lightSetRange) { void* args[]{ &range }; InvokeOk(light, m.lightSetRange, args); }
			if (!request.point && m.lightSetSpotAngle) { void* args[]{ &angle }; InvokeOk(light, m.lightSetSpotAngle, args); }
			if (m.lightSetShadows) { void* args[]{ &shadows }; InvokeOk(light, m.lightSetShadows, args); }
			uint32_t allLayers = 0xFFFFFFFFu;
			if (m.lightSetRenderingLayerMask) { void* args[]{ &allLayers }; InvokeOk(light, m.lightSetRenderingLayerMask, args); }
			if (g_api.urpLightTypeObject && m.urpSetLightLayerMask && m.getComponent)
			{
				void* urp = GetComponentDirect(clone, g_api.urpLightTypeObject);
				if (urp) { void* args[]{ &allLayers }; InvokeOk(urp, m.urpSetLightLayerMask, args); }
			}
		}
		bool enabled = true;
		if (!syntheticPrepared && m.behaviourSetEnabled) { void* args[]{ &enabled }; InvokeOk(light, m.behaviourSetEnabled, args); }
		else if (syntheticPrepared && m.behaviourSetEnabled)
		{
			bool beamLightOff = false; void* args[]{ &beamLightOff }; InvokeOk(light, m.behaviourSetEnabled, args);
		}
		if (m.setActive) { void* args[]{ &enabled }; InvokeOk(clone, m.setActive, args); }
		if (syntheticPrepared && m.gameObjectGetActive)
		{
			bool createdActive = false;
			TryReadBool(m.gameObjectGetActive, clone, createdActive);
			Log("[LTM] synthetic beam activation clone=%p active=%d setActive=%p", clone, createdActive ? 1 : 0, m.setActive);
		}

		// 建灯回读校验：直接调用若未生效，用 runtime_invoke 再写一次并记录。
		{
			const std::string actualName = GetName(light);
			if (actualName != request.name && g_api.stringNew && m.objectSetName)
			{
				void* text = g_api.stringNew(request.name.c_str());
				if (text) { void* nameArgs[]{ text }; InvokeEx(clone, m.objectSetName, nameArgs); }
			}
			float actualIntensity = -1.0f;
			ReadFloat(m.lightGetIntensity, light, actualIntensity);
			if (!syntheticPrepared && fabsf(actualIntensity - intensity) > 0.0001f)
			{
				void* intensityArgs[]{ &intensity };
				InvokeEx(light, m.lightSetIntensity, intensityArgs);
				ReadFloat(m.lightGetIntensity, light, actualIntensity);
			}
			int actualType = -1;
			ReadInt(m.lightGetType, light, actualType);
			char line[256]{};
			snprintf(line, sizeof(line), "name='%s' intensity=%.6f type=%d",
				GetName(light).c_str(), actualIntensity, actualType);
			g_lastCreateVerify = line;
			Log("[LTM] create verify %s -> %s", request.name.c_str(), line);
		}

		Vec3 position = request.position;
		Quat rotation = request.rotation;
		if (request.relative)
		{
			// 相对“镜头前方的舞台中心”摆放（比模板灯位置更贴近人物）
			const Vec3 center = RigCenter(g_rigDistance.load(std::memory_order_relaxed), "auto");
			position.x += center.x;
			position.y += center.y;
			position.z += center.z;
			g_rigCenter = center;
		}
		else if (request.atCamera && !CameraDefaultPose(position, rotation))
		{
			if (!g_lights.empty())
			{
				position = g_lights.front().position;
				position.y += 1.0f;
				rotation = EulerToQuat(g_lights.front().euler);
			}
			else
			{
				position = Vec3{ 0, 6, -5 };
				rotation = EulerToQuat(Vec3{ 55, 0, 0 });
			}
			Log("[LTM] no camera, fallback create position %.1f,%.1f,%.1f", position.x, position.y, position.z);
		}
		Log("[LTM] create configured, placing");
		if (request.hasAim)
		{
			// 瞄准：从灯位置看向 center + aim，使用 +Z 前向
			const Vec3 target{ g_rigCenter.x + request.aim.x,
				g_rigCenter.y + request.aim.y,
				g_rigCenter.z + request.aim.z };
			const Vec3 dir{ target.x - position.x, target.y - position.y, target.z - position.z };
			const float length = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
			if (length > 1e-4f)
			{
				const float pitch = -asinf(std::clamp(dir.y / length, -1.0f, 1.0f));
				const float yaw = atan2f(dir.x, dir.z);
				rotation = EulerToQuat(Vec3{ pitch * 57.29578f, yaw * 57.29578f, 0.0f });
			}
		}
		Vec3 beamMidpoint = position;
		Quat beamRotation = rotation;
		float beamRadius = 0.0f;
		float beamHalfLength = 0.0f;
		const bool syntheticBeamForInfo = syntheticPrepared;
		bool frontDebug = false;
		if (syntheticPrepared)
		{
			frontDebug = g_beamTemplateName == "__front__";
		}
		if (frontDebug)
		{
			// 验证模式：把光柱放到相机正前方 3m、放大，确认渲染管线是否工作。
			void* cameraDebug = m.cameraMain ? InvokeEx(nullptr, m.cameraMain, nullptr).value : nullptr;
			if (cameraDebug && IsAlive(cameraDebug))
			{
				void* cameraGo = GetGameObject(cameraDebug);
				void* cameraTransform = cameraGo ? TransformOf(cameraGo) : nullptr;
				Vec3 cameraPosition; Vec3 cameraEuler;
				if (cameraTransform)
				{
					ReadVec3(m.transformGetPosition, cameraTransform, cameraPosition);
					ReadVec3(m.transformGetEuler, cameraTransform, cameraEuler);
				}
				const float yaw = cameraEuler.y * 0.017453292f;
				const float pitch = cameraEuler.x * 0.017453292f;
				const Vec3 forward{ sinf(yaw) * cosf(pitch), -sinf(pitch), cosf(yaw) * cosf(pitch) };
				beamMidpoint = Vec3{ cameraPosition.x + forward.x * 3.0f, cameraPosition.y + forward.y * 3.0f, cameraPosition.z + forward.z * 3.0f };
				beamRotation = EulerToQuat(cameraEuler);
				beamRadius = 0.8f;
				beamHalfLength = 1.5f;
				Log("[LTM] beam FRONT debug at %.2f,%.2f,%.2f camera=%.2f,%.2f,%.2f", beamMidpoint.x, beamMidpoint.y, beamMidpoint.z, cameraPosition.x, cameraPosition.y, cameraPosition.z);
			}
		}
		if (syntheticPrepared && !frontDebug)
		{
			// 合成光柱的目标高度限制在人物附近：预设里给 Live 舞台的 aim 往往指向高空（y+9），
			// 在摄影棚/近距离视角下会完全飞出画面。这里把目标高度压到人物胸口附近。
			const float targetAimY = std::min(request.aim.y, 1.6f);
			const Vec3 target{ g_rigCenter.x + request.aim.x * 0.35f, g_rigCenter.y + targetAimY, g_rigCenter.z + request.aim.z * 0.35f };
			const Vec3 dir{ target.x - position.x, target.y - position.y, target.z - position.z };
			const float length = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
			if (length > 0.05f)
			{
				const Vec3 unit{ dir.x / length, dir.y / length, dir.z / length };
				beamMidpoint = Vec3{ position.x + unit.x * length * 0.5f, position.y + unit.y * length * 0.5f, position.z + unit.z * length * 0.5f };
				const Quat axisFix{ 0.7071068f, 0.0f, 0.0f, 0.7071068f }; // +90° about X
				beamRotation = QuatMultiply(rotation, axisFix);
				beamRadius = std::clamp(length * 0.004f, 0.02f, 0.05f);
				beamHalfLength = std::max(0.6f, length * 0.5f);
			}
		}
		if (void* transform = TransformOf(clone))
		{
			const Vec3 finalPosition = syntheticPrepared ? beamMidpoint : position;
			float positionValues[3]{ finalPosition.x, finalPosition.y, finalPosition.z };
			void* positionArgs[]{ positionValues };
			InvokeOk(transform, m.transformSetPosition, positionArgs);
			const Quat finalRotation = syntheticPrepared ? beamRotation : rotation;
			float rotationValues[4]{ finalRotation.x, finalRotation.y, finalRotation.z, finalRotation.w };
			void* rotationArgs[]{ rotationValues };
			InvokeOk(transform, m.transformSetRotation, rotationArgs);
			if (syntheticPrepared && m.transformSetLocalScale && !syntheticBeam.templateCloned)
			{
				const float widthScale = g_beamWidthScale.load(std::memory_order_relaxed);
				float scale[3]{ beamRadius * widthScale, beamHalfLength, beamRadius * widthScale };
				void* scaleArgs[]{ scale };
				InvokeOk(transform, m.transformSetLocalScale, scaleArgs);
			}
		}

		const int id = GetInstanceId(light);
		if (!id)
		{
			DestroyGameObject(clone);
			return 0;
		}
		if (request.relative)
		{
			g_rigOffsets[id] = request.position;
			g_rigCenter = RigCenter(g_rigDistance.load(std::memory_order_relaxed), "auto");
		}
		if (outInfo)
		{
			LightInfo info;
			info.id = id;
			info.component = light;
			info.transform = TransformOf(clone);
			// 复用路径返回的对象已经由 g_lights 持有根句柄；不要再次 Root，
			// 否则每次导入同一预设都会泄漏两个 GCHandle。
			info.componentHandle = reused ? 0 : RootHandle(info.component);
			info.transformHandle = reused ? 0 : RootHandle(info.transform);
			info.name = request.name;
			if (syntheticPrepared)
			{
				Log("[LTM] beam info fill name=%s object=%p material=%p", request.name.c_str(), syntheticBeam.object, syntheticBeam.material);
				info.beamSynthetic = true;
				info.beamObject = syntheticBeam.object;
				info.beamRenderer = syntheticBeam.renderer;
				info.beamMaterial = syntheticBeam.material;
				info.beamRadius = beamRadius;
				info.beamHalfLength = beamHalfLength;
				info.beamBaseRotation = beamRotation;
				info.beamBasePosition = beamMidpoint;
				info.beamPhase = static_cast<float>((id * 37) % 1000) * 0.01f;
				info.beamSceneHandle = ActiveSceneHandle();
				g_beamIds.insert(id);
				info.beamHandle = RootHandle(info.beamObject);
				info.beamRendererHandle = RootHandle(info.beamRenderer);
				info.beamMaterialHandle = RootHandle(info.beamMaterial);
			}
			if (info.transform) info.path = BuildPath(info.transform);
			ReadInt(m.lightGetType, light, info.type);
			TryReadBool(m.behaviourGetEnabled, light, info.enabled);
			ReadFloat(m.lightGetIntensity, light, info.intensity);
			ReadFloat(m.lightGetRange, light, info.range);
			ReadFloat(m.lightGetSpotAngle, light, info.angle);
			ReadColor(m.lightGetColor, light, info.color);
			if (info.transform)
			{
				ReadVec3(m.transformGetPosition, info.transform, info.position);
				ReadVec3(m.transformGetEuler, info.transform, info.euler);
			}
			if (reused)
			{
				// 复用对象可能本来就是合成光柱：把光柱字段一起带过来，
				// 否则复用时 track 会失去 beamSynthetic 标记，光柱永远不更新材质。
				if (reusedInfo)
				{
					info.beamSynthetic = reusedInfo->beamSynthetic;
					info.beamObject = reusedInfo->beamObject;
					info.beamRenderer = reusedInfo->beamRenderer;
					info.beamMaterial = reusedInfo->beamMaterial;
					info.beamHandle = reusedInfo->beamHandle;
					info.beamRendererHandle = reusedInfo->beamRendererHandle;
					info.beamMaterialHandle = reusedInfo->beamMaterialHandle;
					info.beamRadius = reusedInfo->beamRadius;
					info.beamHalfLength = reusedInfo->beamHalfLength;
					info.beamBaseRotation = reusedInfo->beamBaseRotation;
					info.beamBasePosition = reusedInfo->beamBasePosition;
					info.beamSceneHandle = reusedInfo->beamSceneHandle;
					info.beamPhase = reusedInfo->beamPhase;
				}
				for (LightInfo& existing : g_lights)
				{
					if (existing.id != id) continue;
					info.componentHandle = existing.componentHandle;
					info.transformHandle = existing.transformHandle;
					break;
				}
			}
			*outInfo = std::move(info);
		}
		Log("[LTM] created light id=%d name=%s template=%d(%s) type=%d center=%.1f,%.1f,%.1f",
			id, request.name.c_str(), templateId, templateName.c_str(), type,
			g_rigCenter.x, g_rigCenter.y, g_rigCenter.z);
		return id;
	}

	void DestroyCreatedLightLocked(int id)
	{
		for (const LightInfo& light : g_lights)
		{
			if (light.id != id) continue;
			void* go = light.component && IsAlive(light.component) ? GetGameObject(light.component) : nullptr;
			if (go) DestroyGameObject(go);

			// UnityEngine.Object.Destroy 是延迟销毁：不能在调用返回后立即释放
			// GCHandle。先把托管对象保持 rooted，后续主线程 Tick 确认 fake-null
			// 后再释放，避免对象包装器在销毁阶段被 GC 回收。
			UnrootHandle(const_cast<uint32_t&>(light.beamHandle));
			UnrootHandle(const_cast<uint32_t&>(light.beamRendererHandle));
			UnrootHandle(const_cast<uint32_t&>(light.beamMaterialHandle));
			if (light.componentHandle || light.transformHandle)
			{
				g_retiredLightHandles.push_back(RetiredLightHandles{
					light.component, light.transform,
					light.componentHandle, light.transformHandle,
					g_tickCount + 2
				});
			}
			break;
		}
		g_lights.erase(std::remove_if(g_lights.begin(), g_lights.end(),
			[id](const LightInfo& light) { return light.id == id; }), g_lights.end());
		g_createdIds.erase(id);
		g_beamIds.erase(id);
		g_rigOffsets.erase(id);
		g_snapshots.erase(id);
		g_appliedStatic.erase(id);
		g_appliedPose.erase(id);
		++g_scanRevision;
	}

	void CollectRetiredLightHandlesLocked(bool force = false)
	{
		for (auto it = g_retiredLightHandles.begin(); it != g_retiredLightHandles.end(); )
		{
			if (!force && g_tickCount < it->releaseAfterTick) { ++it; continue; }
			if (!force && ((it->component && IsAlive(it->component)) || (it->transform && IsAlive(it->transform))))
			{
				// Destroy 可能因场景卸载/Unity 时序延后；继续持有句柄，不冒险释放。
				++it;
				continue;
			}
			UnrootHandle(it->componentHandle);
			UnrootHandle(it->transformHandle);
			it = g_retiredLightHandles.erase(it);
		}
	}

	void ClearSceneLightReferencesLocked()
	{
		// Release handle IDs only. Unity objects may already be unloaded.
		for (LightInfo& light : g_lights)
		{
			UnrootHandle(light.componentHandle);
			UnrootHandle(light.transformHandle);
			UnrootHandle(light.beamHandle);
			UnrootHandle(light.beamRendererHandle);
			UnrootHandle(light.beamMaterialHandle);
		}
		g_lights.clear();
		CollectRetiredLightHandlesLocked(true);
		g_deferredCreates.clear();
	}

	void InvalidateCreatedLightStateLocked(int id, bool relative)
	{
		// Creation can reconfigure an existing Unity instance without changing its ID.
		g_snapshots.erase(id);
		g_appliedStatic.erase(id);
		g_appliedPose.erase(id);
		if (!relative) g_rigOffsets.erase(id);
	}

	// ------------------------------------------------------------ queues
	void ProcessQueuesLocked()
	{
		CollectRetiredLightHandlesLocked();
		// 先删除旧的自建灯，再创建新预设灯，避免切换预设时旧灯占满 12 灯上限。
		std::vector<int> deletes;
		deletes.swap(g_deleteQueue);
		for (int id : deletes) DestroyCreatedLightLocked(id);

		std::vector<int> disables;
		disables.swap(g_disableQueue);
		for (int id : disables)
		{
			for (LightInfo& light : g_lights)
			{
				if (light.id != id || !light.component || !IsAlive(light.component)) continue;
				bool value = false;
				void* args[]{ &value };
				const bool invoked = g_api.methods.behaviourSetEnabled &&
					InvokeOk(light.component, g_api.methods.behaviourSetEnabled, args);
				bool actual = light.enabled;
				if (TryReadBool(g_api.methods.behaviourGetEnabled, light.component, actual))
					light.enabled = actual;
				else if (invoked)
					light.enabled = false;
				Log("[LTM] disable unused created light id=%d invoked=%d enabled=%d",
					id, invoked ? 1 : 0, light.enabled ? 1 : 0);
				break;
			}
		}

		// Bound attempts as well as successful creations to limit work on the Unity thread.
		constexpr int kMaxCreateAttemptsPerTick = 2;
		for (int attempt = 0; attempt < kMaxCreateAttemptsPerTick && !g_createQueue.empty(); ++attempt)
		{
			CreateRequest request = std::move(g_createQueue.front());
			g_createQueue.erase(g_createQueue.begin());
			const bool reusable = !request.name.empty() && std::any_of(
				g_lights.begin(), g_lights.end(), [&](const LightInfo& light) {
					return g_createdIds.count(light.id) != 0 &&
						(light.name == request.name || IsUnreservedLightLocked(light)) &&
						light.component && IsAlive(light.component);
				});
			if (static_cast<int>(g_createdIds.size()) >= g_lightLimit.load(std::memory_order_relaxed) && !reusable)
			{
				Log("[LTM] created light limit reached (%d), dropping '%s'", g_lightLimit.load(std::memory_order_relaxed), request.name.c_str());
				continue;
			}
			LightInfo created;
			const int id = CreateLight(request, &created);
			if (id)
			{
				g_createdIds.insert(id);
				InvalidateCreatedLightStateLocked(id, request.relative);
				bool exists = false;
				for (LightInfo& existing : g_lights)
				{
					if (existing.id != id) continue;
					existing = std::move(created);
					exists = true;
					break;
				}
				if (!exists) g_lights.push_back(std::move(created));
				++g_scanRevision;
			}
			else Log("[LTM] queued create failed name='%s' kind='%s'", request.name.c_str(), request.kind.c_str());
		}

		std::vector<MoveRequest> moves;
		moves.swap(g_moveQueue);
		for (const MoveRequest& move : moves)
		{
			for (LightInfo& light : g_lights)
			{
				if (light.id != move.id || !light.transform) continue;
				float values[3]{ move.position.x, move.position.y, move.position.z };
				void* args[]{ values };
				InvokeOk(light.transform, g_api.methods.transformSetPosition, args);
				light.position = move.position;
				if (move.hasRotation)
				{
					const Quat rotation = EulerToQuat(move.rotation);
					float rotationValues[4]{ rotation.x, rotation.y, rotation.z, rotation.w };
					void* rotationArgs[]{ rotationValues };
					InvokeOk(light.transform, g_api.methods.transformSetRotation, rotationArgs);
					light.euler = move.rotation;
				}
				g_appliedPose.erase(move.id);
				break;
			}
		}
	}

	// 解析 Track 与当前场景灯的对应关系（每帧调用，只用最新扫描结果，避免悬空指针）。
	constexpr char kStageFixturePath[] = "RealLight/Real Ligh_Actor/Spot Light_LightShaft";
	constexpr char kStageFixtureStage[] = "env_3d_live_all006-00-night";
	bool HasStageBeamLocked(int id);
	bool IsStageFixtureLocked(int id);
    bool ProtectedStageLightLocked(const LightInfo& light);
	// Stage-owned tracks may only be written while their lease is valid in the
	// same frame. Otherwise Unity may already be tearing the scene down and a
	// write through the cached wrapper faults inside GameAssembly's GC check.
	bool StageTrackWritableLocked(int id);

	void ResolveTracksLocked()
	{
		for (Track& track : g_tracks)
		{
			const LightInfo* match = nullptr;
			std::string status = "missing";
			std::string note;
			const bool stageFixture = track.stageOwned || track.path == kStageFixturePath;
			// Exact path first: two scene lights can share a name, so a name alone is not identity.
			for (const LightInfo& light : g_lights)
			{
				if (light.id != track.id) continue;
				if ((stageFixture || ProtectedStageLightLocked(light)) && !HasStageBeamLocked(light.id)) continue;
				if (!track.name.empty() && light.name != track.name) continue;
				if (!track.path.empty() && !light.path.empty() && light.path != track.path) continue;
				match = &light;
				break;
			}
			if (!match && !stageFixture && !track.name.empty())
			{
				std::vector<const LightInfo*> named;
				for (const LightInfo& light : g_lights)
					if (light.name == track.name && !ProtectedStageLightLocked(light)) named.push_back(&light);
				std::vector<const LightInfo*> pathed;
				for (const LightInfo* candidate : named)
					if (!track.path.empty() && candidate->path == track.path) pathed.push_back(candidate);
				if (pathed.size() == 1) match = pathed.front();
				else if (named.size() == 1) match = named.front();
				else if (named.empty())
				{
					const bool pendingCreate = std::any_of(g_createQueue.begin(), g_createQueue.end(),
						[&](const CreateRequest& request) { return request.name == track.name; });
					const bool budgetFull = static_cast<int>(g_createdIds.size() + g_createQueue.size()) >=
						g_lightLimit.load(std::memory_order_relaxed);
					if (pendingCreate)
					{
						status = "pending";
						note = "等待创建该灯";
					}
					else if (budgetFull)
					{
						status = "budget";
						note = "灯位已满，无法创建";
					}
					else note = "当前场景没有该灯";
				}
				else
				{
					status = "ambiguous";
					note = "场景中有 " + std::to_string(named.size()) + " 盏同名灯，未自动绑定";
				}
			}
			track.bindStatus = match ? "ok" : status;
			track.bindNote = match ? std::string() : note;

			const bool sameBinding = match && track.component == match->component &&
				track.transform == match->transform && track.resolved;
			if (sameBinding) continue;

			// 即使 InstanceID 相同，只要 Unity wrapper 指针变化也必须重新绑定。
			// 旧逻辑只比较 ID，会继续使用已从扫描列表淘汰的旧对象。
			UnrootHandle(track.componentHandle);
			UnrootHandle(track.transformHandle);
			track.component = nullptr;
			track.transform = nullptr;
			track.resolved = false;

			if (!match)
			{
				static uint64_t lastMissingRevision = 0;
				if (lastMissingRevision != g_trackRevision)
				{
					lastMissingRevision = g_trackRevision;
					Log("[LTM] track %s name='%s' path='%s' id=%d lights=%zu note='%s'",
						track.bindStatus.c_str(), track.name.c_str(), track.path.c_str(), track.id,
						g_lights.size(), track.bindNote.c_str());
				}
				continue;
			}

			track.id = match->id;
			track.component = match->component;
			track.transform = match->transform;
			track.beamSynthetic = match->beamSynthetic;
			if (track.name.find("Beam") != std::string::npos)
				Log("[LTM] bind %s beam=%d id=%d component=%p", track.name.c_str(), track.beamSynthetic ? 1 : 0, track.id, track.component);
			track.beamObject = match->beamObject;
			track.beamRenderer = match->beamRenderer;
			track.beamMaterial = match->beamMaterial;
			track.beamRadius = match->beamRadius;
			track.beamHalfLength = match->beamHalfLength;
			track.beamBaseRotation = match->beamBaseRotation;
			track.beamBasePosition = match->beamBasePosition;
			track.beamSceneHandle = match->beamSceneHandle;
			track.beamPhase = match->beamPhase;
			track.componentHandle = RootHandle(track.component);
			track.transformHandle = RootHandle(track.transform);
			track.resolved = track.component != nullptr && track.transform != nullptr;
			{
				// 解析时缓存轨道角色，避免每帧小写化分配。
				std::string lowered;
				lowered.reserve(track.name.size());
				for (char ch : track.name) lowered.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(ch))));
				track.actorRole = 0;
				if (lowered.find("key") != std::string::npos) track.actorRole = 1;
				else if (lowered.find("back") != std::string::npos) track.actorRole = 2;
				else if (lowered.find("top") != std::string::npos) track.actorRole = 3;
			}
		}
	}

	// ----------------------------------------------------------------- apply
	bool SnapshotLocked(int id, const LightInfo& light)
	{
		if (!IsAlive(light.component) || !IsAlive(light.transform)) return false;
		auto& snapshot = g_snapshots[id];
		if (snapshot.valid) return true;
		snapshot.valid = true;
		snapshot.enabled = ReadBool(g_api.methods.behaviourGetEnabled, light.component, light.enabled);
		snapshot.color = light.color;
		ReadColor(g_api.methods.lightGetColor, light.component, snapshot.color);
		snapshot.intensity = light.intensity;
		ReadFloat(g_api.methods.lightGetIntensity, light.component, snapshot.intensity);
		snapshot.range = light.range;
		ReadFloat(g_api.methods.lightGetRange, light.component, snapshot.range);
		snapshot.angle = light.angle;
		ReadFloat(g_api.methods.lightGetSpotAngle, light.component, snapshot.angle);
		snapshot.position = light.position;
		ReadVec3(g_api.methods.transformGetPosition, light.transform, snapshot.position);
		Vec3 euler = light.euler;
		ReadVec3(g_api.methods.transformGetEuler, light.transform, euler);
		snapshot.rotation = EulerToQuat(euler);
		return true;
	}

	const LightInfo* FindLightLocked(int id)
	{
		for (const LightInfo& light : g_lights) if (light.id == id) return &light;
		return nullptr;
	}

	float IntensityCapForTrack(const Track& track)
	{
        constexpr std::string_view beam="beam";
        const auto found=std::search(track.name.begin(),track.name.end(),beam.begin(),beam.end(),
            [](unsigned char a,char b){return std::tolower(a)==b;});
        return found!=track.name.end() ? kMaxBeamIntensity : kMaxWrittenIntensity;
	}

	void ApplyStaticsLocked()
	{
		for (Track& track : g_tracks)
		{
			if (!track.resolved || !track.component) continue;
			if (track.stageOwned && !StageTrackWritableLocked(track.id))
			{
				static bool loggedStale = false;
				if (!loggedStale) { loggedStale = true; Log("[LTM] stage track %d lease lost before static write; skipping", track.id); }
				track.resolved = false;
				continue;
			}
			if (track.beamSynthetic || g_beamIds.count(track.id)) continue; // 光柱不参与普通灯属性写入
			if (!IsAlive(track.component) || !IsAlive(track.transform))
			{
				// 场景切换后旧灯已销毁：只标记失效，不自动扫描（扫描会打断场景加载）。
				track.resolved = false;
				continue;
			}
			const LightInfo* info = FindLightLocked(track.id);
			if (!info) continue;
			if (info->beamSynthetic && !track.beamSynthetic)
			{
				track.beamSynthetic = true;
				track.beamObject = info->beamObject;
				track.beamRenderer = info->beamRenderer;
				track.beamMaterial = info->beamMaterial;
				track.beamRadius = info->beamRadius;
				track.beamHalfLength = info->beamHalfLength;
				track.beamBaseRotation = info->beamBaseRotation;
				track.beamBasePosition = info->beamBasePosition;
				track.beamSceneHandle = info->beamSceneHandle;
				track.beamPhase = info->beamPhase;
				Log("[LTM] beam fields synced from info %s", track.name.c_str());
			}
			SnapshotLocked(track.id, *info);
			auto& applied = g_appliedStatic[track.id];
			const bool colorChanged = !applied.valid ||
				fabsf(applied.color.r - track.color.r) > 1e-4f || fabsf(applied.color.g - track.color.g) > 1e-4f ||
				fabsf(applied.color.b - track.color.b) > 1e-4f;
			if (colorChanged && g_api.methods.lightSetColor)
			{
				float rgba[4]{ track.color.r, track.color.g, track.color.b, std::max(0.0f, std::min(1.0f, track.color.a)) };
				void* args[]{ rgba };
				InvokeOk(track.component, g_api.methods.lightSetColor, args);
			}
			const bool enabledChanged = !applied.valid || applied.enabled != track.enabled;
			if (enabledChanged && g_api.methods.behaviourSetEnabled)
			{
				bool value = track.enabled;
				void* args[]{ &value };
				InvokeOk(track.component, g_api.methods.behaviourSetEnabled, args);
			}
			const float gain = g_gain.load(std::memory_order_relaxed);
			const float scaledIntensity = std::clamp(track.intensity * gain, 0.0f, IntensityCapForTrack(track));
			if ((!applied.valid || fabsf(applied.intensity - scaledIntensity) > 1e-4f) && g_api.methods.lightSetIntensity)
			{
				float value = scaledIntensity;
				void* args[]{ &value };
				InvokeOk(track.component, g_api.methods.lightSetIntensity, args);
				if (!applied.valid)
					Log("[LTM] apply track=%s raw=%.2f gain=%.1f written=%.2f",
						track.name.c_str(), track.intensity, gain, scaledIntensity);
			}
			if ((!applied.valid || fabsf(applied.range - track.range) > 1e-4f) && g_api.methods.lightSetRange &&
				(!g_follow || !g_appliedPose.count(track.id) || g_appliedPose.at(track.id).range < 0))
			{
				float value = track.range;
				void* args[]{ &value };
				InvokeOk(track.component, g_api.methods.lightSetRange, args);
			}
			if ((!applied.valid || fabsf(applied.angle - track.angle) > 1e-4f) && g_api.methods.lightSetSpotAngle &&
				(!g_follow || !g_appliedPose.count(track.id) || g_appliedPose.at(track.id).angle < 0))
			{
				float value = track.angle;
				void* args[]{ &value };
				InvokeOk(track.component, g_api.methods.lightSetSpotAngle, args);
			}
			applied.valid = true;
			applied.enabled = track.enabled;
			applied.color = track.color;
			applied.intensity = scaledIntensity;
			applied.range = track.range;
			applied.angle = track.angle;
		}
	}

	struct Pose
	{
		Vec3 position;
		Quat rotation;
		bool enabled = true;
		Color color;
		float intensity = 0.0f;
		bool hasColor = false;
		bool hasPosition = true;
		bool hasRotation = true;
		float range = -1;
		float angle = -1;
	};

	bool SampleTrack(const Track& track, double time, Pose& pose)
	{
		if (track.keys.empty() || !std::isfinite(time)) return false;
		const auto& keys = track.keys;
		const auto fillColor = [&pose](const Key& key) {
			if (key.intensity < 0.0f) { pose.hasColor = false; return; }
			pose.color = key.color;
			pose.intensity = key.intensity;
			pose.hasColor = true;
		};
		if (time <= keys.front().time)
		{
			pose.position = keys.front().position;
			pose.rotation = EulerToQuat(keys.front().rotation);
			pose.enabled = keys.front().enabled;
			pose.hasPosition = keys.front().hasPosition;
			pose.hasRotation = keys.front().hasRotation;
			pose.range = keys.front().range;
			pose.angle = keys.front().angle;
			fillColor(keys.front());
			return true;
		}
		// Decimal round-trips can put a preview a few ULPs before its cue.
		constexpr double cueTolerance = 1e-12;
		const double cueTime = time + cueTolerance;
		if (cueTime >= keys.back().time)
		{
			pose.position = keys.back().position;
			pose.rotation = EulerToQuat(keys.back().rotation);
			pose.enabled = keys.back().enabled;
			pose.hasPosition = keys.back().hasPosition;
			pose.hasRotation = keys.back().hasRotation;
			pose.range = keys.back().range;
			pose.angle = keys.back().angle;
			fillColor(keys.back());
			return true;
		}
		const auto next = std::upper_bound(keys.begin() + 1, keys.end(), cueTime,
			[](double sampleTime, const Key& key) { return sampleTime < key.time; });
		const Key& a = *(next - 1);
		const Key& b = *next;
		const double span = b.time - a.time;
		const float fraction = span > 1e-9 ? static_cast<float>(std::clamp((time - a.time) / span, 0.0, 1.0)) : 0.0f;
    const float alpha = track.stageOwned ? fraction + .16f*fraction*(1.f-fraction)*(2.f*fraction-1.f) : fraction;
		const auto interpolateProperty = [alpha](float left, float right) {
			if (left < 0) return right;
			if (right < 0) return left;
			return left + (right - left) * alpha;
		};
		pose.range = interpolateProperty(a.range, b.range);
		pose.angle = interpolateProperty(a.angle, b.angle);
		pose.position = Vec3{
			a.position.x + (b.position.x - a.position.x) * alpha,
			a.position.y + (b.position.y - a.position.y) * alpha,
			a.position.z + (b.position.z - a.position.z) * alpha };
		pose.rotation = Slerp(EulerToQuat(a.rotation), EulerToQuat(b.rotation), alpha);
		pose.enabled = a.enabled;
		pose.hasPosition = a.hasPosition && b.hasPosition;
		pose.hasRotation = a.hasRotation && b.hasRotation;
		if (!pose.hasPosition)
		{
			pose.position = a.hasPosition ? a.position : b.position;
			pose.hasPosition = a.hasPosition || b.hasPosition;
		}
		if (!pose.hasRotation)
		{
			pose.rotation = EulerToQuat(a.hasRotation ? a.rotation : b.rotation);
			pose.hasRotation = a.hasRotation || b.hasRotation;
		}
		if (a.intensity >= 0.0f && b.intensity >= 0.0f)
		{
			pose.color = Color{
				a.color.r + (b.color.r - a.color.r) * alpha,
				a.color.g + (b.color.g - a.color.g) * alpha,
				a.color.b + (b.color.b - a.color.b) * alpha,
				1.0f };
			pose.intensity = a.intensity + (b.intensity - a.intensity) * alpha;
			pose.hasColor = true;
		}
		else fillColor(a.intensity >= 0.0f ? a : b);
		return true;
	}

	double CurrentApplyTimeLocked()
	{
		if (g_transport.available && g_transport.playing)
            return g_transport.nativeClock ? g_transport.time : webClock.at(GetTickCount64(), g_transport.duration);
		if (g_previewValid) return g_previewTime;
		if (g_hasTransportSample) return g_transport.time;
		return 0.0;
	}

	bool SameQuat(const Quat& a, const Quat& b)
	{
        // Squared distance remains precise for slow sweeps where dot rounds to 1.
        const float sign=(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w)<0.f?-1.f:1.f;
        const float x=a.x-sign*b.x, y=a.y-sign*b.y, z=a.z-sign*b.z, w=a.w-sign*b.w;
        return x*x+y*y+z*z+w*w < 1e-8f;
	}

	// 原生体积光束：GakuStage 挂载的舞台用 VLB 画可见光束。类型按托管名解析，
	// 解析不到就返回空列表，绝不因为缺程序集而让工具失败。
	void* BeamTypeObject()
	{
		static void* cached = nullptr;
		static ULONGLONG retryAt = 0;
        const auto now = GetTickCount64();
        if (cached || now < retryAt) return cached;
        retryAt = now + 3000;
		if (!g_api.methods.typeGetType || !g_api.stringNew) return nullptr;
		void* klass = FindClassAnywhere("VLB", "VolumetricLightBeamSD");
		// Only SD fields are validated by MoonSnapshot.
		if (!klass) return nullptr;
		const char* qualified = "VLB.VolumetricLightBeamSD, quaunity-volumetriclightbeam.Runtime";
		void* text = g_api.stringNew(qualified);
		if (!text) return nullptr;
		bool throwOnError = false;
		void* args[]{ text, &throwOnError };
		const Invocation result = InvokeEx(nullptr, g_api.methods.typeGetType, args);
		cached = (result.ok && result.value) ? result.value : nullptr;
		Log("[LTM] beam type %s -> %p", qualified, cached);
		return cached;
	}

	std::vector<void*> FindBeams(bool includeInactive = false)
	{
		std::vector<void*> beams;
		void* type = BeamTypeObject();
		if (!type || !g_api.methods.findAll) return beams;
		using FindAllFn = void* (*)(void*, bool);
		void* array = reinterpret_cast<FindAllFn>(*reinterpret_cast<void**>(g_api.methods.findAll))(type, includeInactive);
		if (!array) return beams;
		const uintptr_t count = g_api.arrayLength(array);
		if (count == 0 || count > 2048) return beams;
		void** items = reinterpret_cast<void**>(static_cast<char*>(array) + 0x20);
		for (uintptr_t index = 0; index < count && beams.size() < 128; ++index)
			if (items[index]) beams.push_back(items[index]);
		return beams;
	}

	struct StageBeamState
	{
		void* beam = nullptr;
		void* refresh = nullptr;
		void* inside = nullptr;
		void* outside = nullptr;
		void* color = nullptr;
		float savedInside = 0;
		float savedOutside = 0;
		Color savedColor{};
		bool savedEnabled = false;
		void* colorMode = nullptr;
		void* colorFromLight = nullptr;
		void* intensityFromLight = nullptr;
		void* intensityModeAdvanced = nullptr;
		int savedColorMode = 0;
		bool savedColorFromLight = false;
		bool savedIntensityFromLight = false;
		bool savedIntensityModeAdvanced = false;
		GakuStageLightingLeaseV1 lease{};
		int scene = 0;
		uint64_t token = 0;
	};
	std::unordered_map<int, StageBeamState> g_stageBeams;

	bool HasStageBeamLocked(int id) { return g_stageBeams.count(id) != 0; }

	// Updated by Tick. The panel reads these values without invoking Unity from WebView.
	struct StagePanelState
    {
        bool stock=false;
        Stage2::Flags flags{};
		std::string stage;
		const char* status = "waiting";
		int scene = 0;
		struct Fixture { int id; std::string name; std::string path; bool beam; bool leased; Vec3 pos; Vec3 rot; };
		std::vector<Fixture> fixtures;
	};
	StagePanelState g_stagePanel;
	// Light enumeration must stay off while a Stage mount is being replaced:
	// FindObjectsOfType during bundle loading faults in GameAssembly's GC check.
	std::chrono::steady_clock::time_point g_stageScanHold{};

	bool IsStageFixtureLocked(int id)
	{
		return std::any_of(g_stagePanel.fixtures.begin(), g_stagePanel.fixtures.end(),
			[&](const auto& fixture) { return fixture.id == id; });
	}
	struct StagePanelCommand { bool release; int scene; int light; };
	std::optional<StagePanelCommand> g_stagePanelCommand;
	unsigned g_stagePanelCommandRevision = 0;
	std::string g_stagePanelCommandError;

	#include "Stage2Bridge.inl"
    // Generic binding and the periodic scene dimmer must not bypass Stage handoff.
    bool ProtectedStageLightLocked(const LightInfo& light) {
        return light.path==kStageFixturePath || HasStageBeamLocked(light.id) ||
            IsStageFixtureLocked(light.id) ||
            (stageLoaded() && !g_createdIds.count(light.id) && Stage2::candidate(light.path,light.type));
    }
    bool StageLightingLeaseService(GakuStageLightingLeaseV1& lease)
    {
        if (g_stagePanel.stock) {
            if (!localStage.scene || !stageLoaded() || g_stagePanel.stage!=stageNow.activeStageId) return false;
            lease={1,sizeof(lease),LocalAcquire,LocalValidate,LocalRelease};
            return true;
        }
		return g_host && g_host->queryService &&
			g_host->queryService(g_host->hostContext, GAKU_STAGE_LIGHTING_LEASE_SERVICE,
				GAKU_STAGE_LIGHTING_LEASE_VERSION, sizeof(lease), &lease) == GAKU_OK &&
			lease.abiVersion == GAKU_STAGE_LIGHTING_LEASE_VERSION && lease.structSize == sizeof(lease) &&
			lease.acquire && lease.validate && lease.release;
	}

	int GetObjectScene(void* go)
	{
		if (!go || !g_api.unbox || !g_api.methods.gameObjectGetScene || !g_api.methods.sceneGetHandle) return 0;
		const auto scene = InvokeEx(go, g_api.methods.gameObjectGetScene, nullptr);
		void* value = scene.ok && scene.value ? g_api.unbox(scene.value) : nullptr;
		int handle = 0;
		return value && ReadInt(g_api.methods.sceneGetHandle, value, handle) ? handle : 0;
	}

	bool AttachStageBeamLocked(int lightId, void* lightComponent)
	{
		void* lightGo = GetGameObject(lightComponent);
		if (!lightGo) return false;
		void* type = BeamTypeObject();
		void* matched = type ? GetComponentDirect(lightGo, type) : nullptr;
		if (matched && !IsAlive(matched)) return false;
		StageBeamState state;
		state.beam = matched;
		state.scene = GetObjectScene(lightGo);
		const int beamId = matched ? GetInstanceId(matched) : 0;
		if (g_stagePanel.stock && (state.scene!=localStage.scene || !IsStageFixtureLocked(lightId))) return false;
        if (!state.scene || (matched && !beamId) || !StageLightingLeaseService(state.lease)) return false;
		if (matched)
		{
			if (!g_api.findField || !g_api.objectClassOf || !g_api.fieldGetValue || !g_api.fieldSetValue ||
				!g_api.methods.behaviourSetEnabled) return false;
			void* klass = g_api.objectClassOf(matched);
			if (!klass) return false;
			state.refresh = Method(klass, "UpdateAfterManualPropertyChange", 0);
			state.inside = g_api.findField(klass, "intensityInside");
			state.outside = g_api.findField(klass, "intensityOutside");
			state.color = g_api.findField(klass, "color");
			state.colorMode = g_api.findField(klass, "colorMode");
			state.colorFromLight = g_api.findField(klass, "colorFromLight");
			state.intensityFromLight = g_api.findField(klass, "intensityFromLight");
			state.intensityModeAdvanced = g_api.findField(klass, "intensityModeAdvanced");
			if (!state.refresh || !state.inside || !state.outside || !state.color || !state.colorMode ||
				!state.colorFromLight || !state.intensityFromLight || !state.intensityModeAdvanced ||
				!TryReadBool(g_api.methods.behaviourGetEnabled, matched, state.savedEnabled))
			{
				Log("[LTM] stage beam members refresh=%p inside=%p outside=%p color=%p colorMode=%p colorFromLight=%p intensityFromLight=%p advanced=%p",
					state.refresh, state.inside, state.outside, state.color, state.colorMode,
					state.colorFromLight, state.intensityFromLight, state.intensityModeAdvanced);
				return false;
			}
			g_api.fieldGetValue(matched, state.inside, &state.savedInside);
			g_api.fieldGetValue(matched, state.outside, &state.savedOutside);
			g_api.fieldGetValue(matched, state.color, &state.savedColor);
			g_api.fieldGetValue(matched, state.colorMode, &state.savedColorMode);
			g_api.fieldGetValue(matched, state.colorFromLight, &state.savedColorFromLight);
			g_api.fieldGetValue(matched, state.intensityFromLight, &state.savedIntensityFromLight);
			g_api.fieldGetValue(matched, state.intensityModeAdvanced, &state.savedIntensityModeAdvanced);
			if (!std::isfinite(state.savedInside) || !std::isfinite(state.savedOutside)) return false;
		}
		// GakuStage retains the mounted beam. LTM's GCHandle API is disabled on this runtime.
		const GakuStatus result = state.lease.acquire(state.scene, lightId, beamId, &state.token);
		if (result != GAKU_OK || !state.token)
		{
			Log("[LTM] Stage rejected fixture lease scene=%d light=%d beam=%d status=%d", state.scene, lightId, beamId, result);
			return false;
		}
		g_stageBeams.emplace(lightId, state);
		return true;
	}

	bool WriteStageBeam(const StageBeamState& state, Color color, float inside, float outside, bool enabled, bool restoring)
	{
		if (!IsAlive(state.beam)) return false;
		int colorMode = restoring ? state.savedColorMode : 0;
		bool colorFromLight = restoring && state.savedColorFromLight;
		bool intensityFromLight = restoring && state.savedIntensityFromLight;
		bool intensityModeAdvanced = !restoring || state.savedIntensityModeAdvanced;
		if (state.colorMode) g_api.fieldSetValue(state.beam, state.colorMode, &colorMode);
		if (state.colorFromLight) g_api.fieldSetValue(state.beam, state.colorFromLight, &colorFromLight);
		if (state.intensityFromLight) g_api.fieldSetValue(state.beam, state.intensityFromLight, &intensityFromLight);
		if (state.intensityModeAdvanced) g_api.fieldSetValue(state.beam, state.intensityModeAdvanced, &intensityModeAdvanced);
		g_api.fieldSetValue(state.beam, state.inside, &inside);
		g_api.fieldSetValue(state.beam, state.outside, &outside);
		g_api.fieldSetValue(state.beam, state.color, &color);
		void* args[]{ &enabled };
		return InvokeOk(state.beam, g_api.methods.behaviourSetEnabled, args) &&
			InvokeOk(state.beam, state.refresh, nullptr);
	}

	void ApplyStageBeamLocked(int lightId, const Pose& pose)
	{
		const auto found = g_stageBeams.find(lightId);
		if (found == g_stageBeams.end() || !found->second.beam) return;
		const float intensity = std::max(0.0f, pose.intensity) / 80.0f;
		WriteStageBeam(found->second, pose.color, intensity, intensity, pose.enabled, false);
	}

	bool StageLeaseCurrent(const StageBeamState& state)
	{
		return state.token && state.lease.validate && state.lease.validate(state.scene, state.token) == GAKU_OK;
	}

	bool StageTrackWritableLocked(int id)
	{
		const auto found = g_stageBeams.find(id);
		return found != g_stageBeams.end() && StageLeaseCurrent(found->second);
	}


#include "Dmx.inl"
// Match only the mounted hmsz-001 receiver, never clone lights or retain Unity objects.
bool MoonSnapshot(void* matched, StageBeamState& state) {
 state.beam=matched;
		if (matched)
		{
			if (!g_api.findField || !g_api.objectClassOf || !g_api.fieldGetValue || !g_api.fieldSetValue ||
				!g_api.methods.behaviourSetEnabled) return false;
			void* klass = g_api.objectClassOf(matched);
			if (!klass) return false;
			state.refresh = Method(klass, "UpdateAfterManualPropertyChange", 0);
			state.inside = g_api.findField(klass, "intensityInside");
			state.outside = g_api.findField(klass, "intensityOutside");
			state.color = g_api.findField(klass, "color");
			state.colorMode = g_api.findField(klass, "colorMode");
			state.colorFromLight = g_api.findField(klass, "colorFromLight");
			state.intensityFromLight = g_api.findField(klass, "intensityFromLight");
			state.intensityModeAdvanced = g_api.findField(klass, "intensityModeAdvanced");
			if (!state.refresh || !state.inside || !state.outside || !state.color || !state.colorMode ||
				!state.colorFromLight || !state.intensityFromLight || !state.intensityModeAdvanced ||
				!TryReadBool(g_api.methods.behaviourGetEnabled, matched, state.savedEnabled))
			{
				Log("[LTM] stage beam members refresh=%p inside=%p outside=%p color=%p colorMode=%p colorFromLight=%p intensityFromLight=%p advanced=%p",
					state.refresh, state.inside, state.outside, state.color, state.colorMode,
					state.colorFromLight, state.intensityFromLight, state.intensityModeAdvanced);
				return false;
			}
			g_api.fieldGetValue(matched, state.inside, &state.savedInside);
			g_api.fieldGetValue(matched, state.outside, &state.savedOutside);
			g_api.fieldGetValue(matched, state.color, &state.savedColor);
			g_api.fieldGetValue(matched, state.colorMode, &state.savedColorMode);
			g_api.fieldGetValue(matched, state.colorFromLight, &state.savedColorFromLight);
			g_api.fieldGetValue(matched, state.intensityFromLight, &state.savedIntensityFromLight);
			g_api.fieldGetValue(matched, state.intensityModeAdvanced, &state.savedIntensityModeAdvanced);
			if (!std::isfinite(state.savedInside) || !std::isfinite(state.savedOutside)) return false;
		}

 return true;
}
#include "Pivot.inl"
struct MoonSaved {
 StageBeamState original; Quat home;
 std::string path;
 Color lastColor{};
 float lastIntensity=-1.f;
 Pivot::Rig rig{}; bool warned=false;
};
std::unordered_map<int,MoonSaved> moonSaved;

static Vec3 aimCenter{};
static bool aimValid=false;
static int aimScene=0;
static void UpdateFocus(int scene) {
 static ULONGLONG last=0, good=0, boundsAt=0;
 static Vec3 offset{0,1.08f,0};
 static void* prior=nullptr;
 auto now=GetTickCount64();
 auto actor=g_actorPointer.load(std::memory_order_relaxed);
 if(actor!=prior || scene!=aimScene){
   aimValid=false; prior=actor; aimScene=scene; good=0; boundsAt=0; offset={0,1.08f,0};
 }
 if(!actor || !scene || !IsAlive(actor)){aimValid=false;return;}
 auto root=InvokeEx(actor,g_api.methods.componentTransform,nullptr).value;
 Vec3 foot{};
 if(!root || !ReadVec3(g_api.methods.transformGetPosition,root,foot) ||
    !(fabsf(foot.x)<200 && fabsf(foot.z)<200 && fabsf(foot.y)<200)){
   if(now-good>200) aimValid=false;
   return;
 }
 if(now>=boundsAt){
   Vec3 c{}; bool from=false; void* tr=nullptr;
   if(ResolveActorCenter(actor,c,tr,from) && from && fabsf(c.x-foot.x)<12 &&
      fabsf(c.z-foot.z)<12 && fabsf(c.y-foot.y)<6)
     offset={c.x-foot.x,c.y-foot.y+.15f,c.z-foot.z};
   boundsAt=now+120;
 }
 Vec3 goal{foot.x+offset.x,foot.y+offset.y,foot.z+offset.z};
 float k=aimValid?1.f-expf(-float(now-last)/64.f):1.f;
 aimCenter={aimCenter.x+k*(goal.x-aimCenter.x),aimCenter.y+k*(goal.y-aimCenter.y),aimCenter.z+k*(goal.z-aimCenter.z)};
 last=good=now; aimValid=true;
}
static std::vector<void*> AimBeams(int scene,bool release){
 static auto byId=Method(g_api.objectClass,"FindObjectFromInstanceID",1);
 static ULONGLONG next=0;
 auto now=GetTickCount64();
 static int lastScene=0;
 if(scene!=lastScene || release) {next=0;lastScene=scene;}
 if(!release && moonSaved.empty() && now<next) return {};
 if(!byId || release || moonSaved.empty() || now>=next) {
   next=release?0:now+5000;return FindBeams(false);
 }
 std::vector<void*> list; list.reserve(moonSaved.size());
 for(auto& item:moonSaved){
   int id=item.first;void* args[]{&id};
   auto obj=InvokeEx(nullptr,byId,args).value;
   if(obj)list.push_back(obj);
 }
 // A destroyed light must not force a full scan on every frame.
 return list;
}
int moonScene=0;
void MoonUpdate(bool release=false) {
 
 const double clock=CurrentApplyTimeLocked();
 Pose poses[3]{}; Quat delta[3]{}; bool turns[3]{};
 bool external[3]{};
 int scene=0, mask=0;
 for (auto& track:g_tracks) {
  if(!track.stageOwned || !track.resolved) continue;
  int n=track.path=="RealLight/LightShaft/LightShaft_01"?0:
        track.path=="RealLight/LightShaft/LightShaft_02"?1:
        track.path=="RealLight/RealLight_CH/SpotLight_Chara_cut-74"?2:-1;
  if(n<0) continue;
  auto it=g_stageBeams.find(track.id);
  if(it==g_stageBeams.end() || !it->second.beam || !StageLeaseCurrent(it->second)) continue;
  if(scene && scene!=it->second.scene) return;
  scene=it->second.scene;
  const bool sampled=SampleTrack(track,clock,poses[n]);
  if(!release) external[n]=Dmx::apply(track.id,poses[n]);
  if((sampled || external[n]) && poses[n].hasColor) {
    mask|=1<<n;
    Pose first{};
    if(poses[n].hasRotation && SampleTrack(track,0.,first) && first.hasRotation) {
      auto q=first.rotation;
      delta[n]=Multiply(poses[n].rotation,Quat{-q.x,-q.y,-q.z,q.w});
      turns[n]=true;
    }
   }
 }
 if(release && !scene && moonScene){
   for(auto& item:g_stageBeams)
     if(item.second.scene==moonScene && StageLeaseCurrent(item.second)){scene=moonScene;break;}
 }
 aimValid=aimValid && scene==moonScene;
 if(!scene || scene!=moonScene) {moonSaved.clear();moonScene=scene;}
 if(!scene || !g_api.methods.componentTransform) return;
 release=release || mask!=7 || !g_follow;
 if(release && moonSaved.empty()) return;

 if(!release) UpdateFocus(scene); else aimValid=false;
 static ULONGLONG report=0;
 if(GetTickCount64()>report){
   report=GetTickCount64()+5000;
   Log("[LTM] aim valid=%d xyz=%.2f %.2f %.2f cached=%d",int(aimValid),aimCenter.x,aimCenter.y,aimCenter.z,int(moonSaved.size()));
 }
 int writes=0;
 for(auto beam:AimBeams(scene,release)) {
  if(!beam || !IsAlive(beam) || GetObjectScene(GetGameObject(beam))!=scene) continue;
  int id=GetInstanceId(beam);
  if(!id) continue;
  auto transform=InvokeEx(beam,g_api.methods.componentTransform,nullptr).value;
  if(!transform) continue;
  auto it=moonSaved.find(id);
  auto setDirection=[&](Quat q){
    if(it==moonSaved.end()) return;
    auto& rig=it->second.rig;
    if(rig.pan){
      if(!Pivot::drive(rig,transform,q,release) && !it->second.warned){
        it->second.warned=true;
        Log("[LTM] pivot stale or write failed id=%d",id);
      }
      return;
    }
    Quat actual{};
    if(!release && ReadQuat(g_api.methods.transformGetRotation,transform,actual) && SameQuat(actual,q))return;
    void* args[]{&q};
    if(g_api.methods.transformSetRotation) InvokeOk(transform,g_api.methods.transformSetRotation,args);
  };
  std::string newPath;
  if(it==moonSaved.end()) newPath=BuildPath(transform);
  const auto& path=it==moonSaved.end()?newPath:it->second.path;
  if(path.rfind("EquipmentReceiver_hmsz-001/",0)!=0) continue;
  auto pos=path.find("/lightpar-");
  if(pos==std::string::npos) pos=path.find("/lightmoving-");
  if(pos==std::string::npos) continue;
  if(release) {
   if(it==moonSaved.end()) continue;
   auto s=it->second.original; s.beam=beam;
   setDirection(it->second.home);
   WriteStageBeam(s,s.savedColor,s.savedInside,s.savedOutside,s.savedEnabled,true);
   continue;
  }
  if(it==moonSaved.end()) {
   StageBeamState s{};
   if(!MoonSnapshot(beam,s)) continue;
   s.beam=nullptr;
   Vec3 e{};
   if(!ReadVec3(g_api.methods.transformGetEuler,transform,e)) continue;
   it=moonSaved.emplace(id,MoonSaved{s,EulerToQuat(e),path}).first;
   if(path.find("/lightmoving-")!=std::string::npos){
     auto& rig=it->second.rig;
     bool bound=Pivot::bind(rig,transform);
     Log("[LTM] pivot id=%d bound=%d pan=%d tilt=%d path=%s",id,int(bound),rig.pan,rig.tilt,path.c_str());
   }
  }
  auto s=it->second.original; s.beam=beam;
  unsigned index=0;
  for(auto j=pos+1;j<path.size() && path[j]!='/';++j)
   if(path[j]>='0' && path[j]<='9') index=index*10+path[j]-'0';
  auto& p=poses[index%3];

  Vec3 origin{};
  if(!external[index%3] && aimValid && ReadVec3(g_api.methods.transformGetPosition,transform,origin)){
    auto q=LookRotationTowards(origin,aimCenter);
    bool follow=index%6==0;
    if(!follow){
      float phase=float(clock)*.81f+float(index)*.55f;
      float yaw=45.f*sinf(phase);
      float lift=-13.f*(1.f-cosf(phase*2.f));
      q=Multiply(EulerToQuat(Vec3{0,yaw,0}),Multiply(q,EulerToQuat(Vec3{lift,0,0})));
    }
    setDirection(q);
  } else if(turns[index%3]) setDirection(Multiply(delta[index%3],it->second.home));
  float v=std::clamp(p.intensity*g_gain.load()/10.f,0.f,1.f);
  if(!external[index%3] && aimValid && index%6==0) v*=.55f;
  if(!p.enabled) v=0.f;
  auto& cached=it->second;
  if(fabsf(cached.lastIntensity-v)<1e-5f && fabsf(cached.lastColor.r-p.color.r)<1e-5f &&
     fabsf(cached.lastColor.g-p.color.g)<1e-5f && fabsf(cached.lastColor.b-p.color.b)<1e-5f) continue;
  if(WriteStageBeam(s,p.color,v,v,true,false)) {
    cached.lastColor=p.color;cached.lastIntensity=v;++writes;
  }
 }
 static ULONGLONG nextLog=0;
 if(writes && GetTickCount64()>=nextLog){
    Log("[LTM] Moon native VLB scene=%d writes=%d",scene,writes);nextLog=GetTickCount64()+5000;
 }
 if(release) moonSaved.clear();
}
	bool DetachStageBeamLocked(int lightId, bool restore = true)
	{
		const auto found = g_stageBeams.find(lightId);
		if (found == g_stageBeams.end()) return false;
		auto& state = found->second;
		const bool owns = StageLeaseCurrent(state);
    if(owns && !moonSaved.empty()) MoonUpdate(true);
		const bool restored = restore && owns && (!state.beam || WriteStageBeam(
			state, state.savedColor, state.savedInside, state.savedOutside, state.savedEnabled, true));
		const bool released = state.lease.release && state.lease.release(state.token) == GAKU_OK;
		if (!released && StageLeaseCurrent(state)) return false;
		g_stageBeams.erase(found);
		return restored && released;
	}

	bool RestoreLightSnapshot(const LightInfo&, const Snapshot&);

	void DropExpiredStageLeasesLocked()
	{
		for (auto it = g_stageBeams.begin(); it != g_stageBeams.end();)
		{
			if (StageLeaseCurrent(it->second))
			{
				if (std::any_of(g_tracks.begin(), g_tracks.end(), [&](const Track& track) { return track.id == it->first; }))
				{ ++it; continue; }
				const auto saved = g_snapshots.find(it->first);
				const auto* light = FindLightLocked(it->first);
				if (saved != g_snapshots.end() && saved->second.valid && light && IsAlive(light->component) && IsAlive(light->transform))
					RestoreLightSnapshot(*light, saved->second);
				const auto id = it++->first;
				g_snapshots.erase(id);
				g_appliedStatic.erase(id);
				g_appliedPose.erase(id);
				DetachStageBeamLocked(id);
				continue;
			}
			const auto id = it->first;
			++it;
			for (auto track = g_tracks.begin(); track != g_tracks.end();)
			{
				if (track->id != id) { ++track; continue; }
				g_retiredTracks.push_back(std::move(*track));
				track = g_tracks.erase(track);
				++g_trackRevision;
			}
			g_snapshots.erase(id);
			g_appliedStatic.erase(id);
			g_appliedPose.erase(id);
			// Validation already failed. Do not re-enter Stage's release path
			// during teardown or query the dead Unity wrappers.
			g_stageBeams.erase(id);
			const auto before = g_lights.size();
			g_lights.erase(std::remove_if(g_lights.begin(), g_lights.end(),
				[id](const LightInfo& light) { return light.id == id; }), g_lights.end());
			if (before != g_lights.size()) ++g_scanRevision;
			Log("[LTM] expired stage lease id=%d removed=%zu remaining=%zu",
				id, before - g_lights.size(), g_stageBeams.size());
		}
	}

	void ApplyPoseLocked(bool force)
	{
    MoonUpdate();
		const double time = CurrentApplyTimeLocked();
		for (Track& track : g_tracks)
		{
			if (!track.resolved || !track.component || !track.transform) continue;
			if (track.stageOwned && !StageTrackWritableLocked(track.id))
			{
				track.resolved = false;
				continue;
			}
			if (track.beamSynthetic || g_beamIds.count(track.id)) continue; // 光柱视觉在主线程更新
			if (!IsAlive(track.transform) || !IsAlive(track.component))
			{
				track.resolved = false;
				continue;
			}
			Pose pose;
			const bool sampled=SampleTrack(track,time,pose);
            const bool dmx=track.stageOwned && Dmx::apply(track.id,pose);
            if(!sampled && !dmx) continue;
            if(!sampled) pose.hasPosition=false;

      if(!dmx && aimValid && track.stageOwned && (track.name=="Spot Light_S_01" || track.name=="Spot Light_S_02" ||
          track.name=="LightShaft_01" || track.name=="LightShaft_02" || track.name=="SpotLight_Chara_cut-74")){
        Vec3 origin{};
        if(ReadVec3(g_api.methods.transformGetPosition,track.transform,origin)){
          pose.hasRotation=true;pose.rotation=LookRotationTowards(origin,aimCenter);
        }
      }
			const float gain = g_gain.load(std::memory_order_relaxed);
			if (GetTickCount64() < g_flashUntil.load(std::memory_order_relaxed))
			{
				pose.color = Color{ 1.0f, 1.0f, 1.0f, 1.0f };
				pose.intensity = g_flashIntensity.load(std::memory_order_relaxed) * gain;
				pose.hasColor = true;
			}
			else if (pose.hasColor) pose.intensity = std::min(pose.intensity * gain, IntensityCapForTrack(track));
			pose.intensity = std::min(pose.intensity, IntensityCapForTrack(track));
			const LightInfo* info = FindLightLocked(track.id);
			if (info && info->beamSynthetic)
			{
				track.beamSynthetic = true;
				track.beamObject = info->beamObject;
				track.beamRenderer = info->beamRenderer;
				track.beamMaterial = info->beamMaterial;
				track.beamRadius = info->beamRadius;
				track.beamHalfLength = info->beamHalfLength;
				track.beamBaseRotation = info->beamBaseRotation;
				track.beamBasePosition = info->beamBasePosition;
				track.beamSceneHandle = info->beamSceneHandle;
				track.beamPhase = info->beamPhase;
			}
			if (info) SnapshotLocked(track.id, *info);
			auto& applied = g_appliedPose[track.id];
			const bool positionChanged = pose.hasPosition && (force || !applied.valid || !applied.hasPosition ||
				fabsf(applied.position.x - pose.position.x) > 1e-5f ||
				fabsf(applied.position.y - pose.position.y) > 1e-5f ||
				fabsf(applied.position.z - pose.position.z) > 1e-5f);
			const bool rotationChanged = pose.hasRotation && (force || !applied.valid || !applied.hasRotation ||
                !SameQuat(applied.rotation, pose.rotation));
            const bool enabledChanged = force || !applied.valid || applied.enabled != pose.enabled;
			const bool colorChanged = pose.hasColor && (force || !applied.hasColor ||
				fabsf(applied.color.r - pose.color.r) > 1e-4f ||
				fabsf(applied.color.g - pose.color.g) > 1e-4f ||
				fabsf(applied.color.b - pose.color.b) > 1e-4f ||
				fabsf(applied.intensity - pose.intensity) > 1e-4f);
			if (colorChanged)
			{
				if (g_api.methods.lightSetColor)
				{
					float color[4]{ pose.color.r, pose.color.g, pose.color.b, 1.0f };
					void* colorArgs[]{ color };
					InvokeOk(track.component, g_api.methods.lightSetColor, colorArgs);
				}
				if (g_api.methods.lightSetIntensity)
				{
					float value = pose.intensity;
					void* intensityArgs[]{ &value };
					InvokeOk(track.component, g_api.methods.lightSetIntensity, intensityArgs);
				}
				applied.color = pose.color;
				applied.intensity = pose.intensity;
				applied.hasColor = true;
			}
			const auto applyProperty = [&](float value, float base, float& previous, void* setter) {
				if (!setter || (value < 0 && previous < 0)) return false;
				const float target = value < 0 ? base : value;
				if (!force && value >= 0 && std::abs(value - previous) < 1e-4f) return false;
				float argument = target;
				void* args[]{ &argument };
				if (!InvokeOk(track.component, setter, args)) return false;
				previous = value;
				return true;
			};
			const bool rangeChanged = applyProperty(pose.range, track.range, applied.range, g_api.methods.lightSetRange);
			const bool angleChanged = applyProperty(pose.angle, track.angle, applied.angle, g_api.methods.lightSetSpotAngle);
			if (pose.hasColor && (colorChanged || enabledChanged || rangeChanged || angleChanged)) ApplyStageBeamLocked(track.id, pose);
			if (!positionChanged && !rotationChanged && !enabledChanged) continue;
			if (positionChanged && !track.beamSynthetic && g_api.methods.transformSetPosition)
			{
				float value[3]{ pose.position.x, pose.position.y, pose.position.z };
				void* args[]{ value };
				InvokeOk(track.transform, g_api.methods.transformSetPosition, args);
			}
			if (rotationChanged && !track.beamSynthetic && g_api.methods.transformSetRotation)
			{
				float value[4]{ pose.rotation.x, pose.rotation.y, pose.rotation.z, pose.rotation.w };
				void* args[]{ value };
				InvokeOk(track.transform, g_api.methods.transformSetRotation, args);
			}
			if (enabledChanged && g_api.methods.behaviourSetEnabled)
			{
				bool value = pose.enabled;
				void* args[]{ &value };
				InvokeOk(track.component, g_api.methods.behaviourSetEnabled, args);
			}
			applied.valid = true;
			if (positionChanged) { applied.position = pose.position; applied.hasPosition = true; }
			if (rotationChanged) { applied.rotation = pose.rotation; applied.hasRotation = true; }
			applied.enabled = pose.enabled;
		}
	}

	bool KeyHeld(int virtualKey)
	{
		return (GetAsyncKeyState(virtualKey) & 0x8000) != 0;
	}

	// Ctrl + 方向键 / PageUp / PageDown 移动选中灯（或离播放头最近的关键帧）。
	// 默认关闭；开启后也只在按住 Ctrl 时生效，避免和面板输入、游戏操作冲突。
	// 光柱视觉统一在主线程 Tick 更新：渲染回调里直接改光柱 transform/material
	// 在场景卸载瞬间可能命中已销毁对象，是 0.9.60 打开摄影场景崩溃的根因。
	void MainThreadBeamUpdate()
	{
		LARGE_INTEGER perfStart, perfFreq;
		QueryPerformanceCounter(&perfStart);
		QueryPerformanceFrequency(&perfFreq);
		g_beamUpdateCount.fetch_add(1, std::memory_order_relaxed);
		struct BeamTimingGuard
		{
			LARGE_INTEGER start;
			LARGE_INTEGER freq;
			~BeamTimingGuard()
			{
				LARGE_INTEGER end;
				QueryPerformanceCounter(&end);
				g_beamUpdateMsTotal.fetch_add(static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart), std::memory_order_relaxed);
			}
		} timing{ perfStart, perfFreq };
		std::lock_guard<std::mutex> lock(g_mutex);
		const ULONGLONG now = GetTickCount64();
		if (now - g_lastSceneChangeTick.load(std::memory_order_relaxed) < 2500) return;
		const float gain = g_gain.load(std::memory_order_relaxed);
		const float bpm = g_beamBpm.load(std::memory_order_relaxed);
		const double rawTime = CurrentApplyTimeLocked();
		double time = rawTime + g_beamBeatOffset.load(std::memory_order_relaxed);
		const ULONGLONG nowTick = GetTickCount64();
		if (!g_previewValid && !g_hasTransportSample)
            time = static_cast<double>(nowTick) * 0.001;
        // 呼吸包络取自 GakuMotion 的舞台灯光采样：四拍一周期、余弦形，
		// 亮度最低 0.4、永不归零，不会像每拍正弦那样过零频闪。
		// 曲目带曲库节拍时按真实歌曲的拍数呼吸，否则退回面板 BPM。
		const float breath = g_libraryTempo.valid
			? BeamBreathAtBeats(LibraryBeatsAt(g_libraryTempo, time))
			: BeamBreath(time, bpm);
		const float pulse = BeamPulse01(breath);
		int activeSceneHandle = 0;
		for (Track& track : g_tracks) if (track.beamSynthetic) { activeSceneHandle = ActiveSceneHandle(); break; }
		// 光柱的 Light 一律关掉，避免颜色串到人物/场景。
		if (g_api.methods.behaviourSetEnabled)
		{
			for (Track& beamTrack : g_tracks)
			{
				if (!g_beamIds.count(beamTrack.id)) continue;
				if (!beamTrack.component || !IsAlive(beamTrack.component)) continue;
				bool off = false;
				void* offArgs[]{ &off };
				InvokeOk(beamTrack.component, g_api.methods.behaviourSetEnabled, offArgs);
				if (g_api.methods.lightSetIntensity)
				{
					float zero = 0.0f;
					void* zeroArgs[]{ &zero };
					InvokeOk(beamTrack.component, g_api.methods.lightSetIntensity, zeroArgs);
				}
			}
		}
		for (Track& track : g_tracks)
		{
			if (!track.beamSynthetic || !track.resolved) continue;
			if (track.beamSceneHandle != 0 && activeSceneHandle != 0 && activeSceneHandle != track.beamSceneHandle) continue;
			if (!IsAlive(track.beamObject) || !IsAlive(track.transform)) continue;
			if (track.component && IsAlive(track.component) && g_api.methods.behaviourSetEnabled)
			{
				bool beamLightOff = false;
				void* lightArgs[]{ &beamLightOff };
				InvokeOk(track.component, g_api.methods.behaviourSetEnabled, lightArgs);
			}
			float intensity = std::clamp(track.intensity * gain, 0.0f, kMaxBeamIntensity);
			Color color = track.color;
			bool enabled = track.enabled;
			Pose pose;
			if (SampleTrack(track, time, pose))
			{
				if (pose.hasColor)
				{
					color = pose.color;
					intensity = std::clamp(pose.intensity, 0.0f, kMaxBeamIntensity);
				}
				enabled = pose.enabled;
				// 灯光轴关键帧驱动：光柱朝向/位置与普通灯走同一条 GakuMotion 时间轴。
				if (pose.hasRotation && g_api.methods.transformSetRotation && fabsf(track.beamBaseRotation.w) > 1e-4f)
				{
					const Quat finalRotation = QuatMultiply(pose.rotation, track.beamBaseRotation);
					float value[4]{ finalRotation.x, finalRotation.y, finalRotation.z, finalRotation.w };
					void* args[]{ value };
					InvokeOk(track.transform, g_api.methods.transformSetRotation, args);
					track.lastBeamRotation = finalRotation;
				}
				if (pose.hasPosition && g_api.methods.transformSetPosition)
				{
					const Vec3 position{ track.beamBasePosition.x + pose.position.x,
						track.beamBasePosition.y + pose.position.y,
						track.beamBasePosition.z + pose.position.z };
					if (fabsf(position.x - track.lastBeamPosition.x) > 1e-4f ||
						fabsf(position.y - track.lastBeamPosition.y) > 1e-4f ||
						fabsf(position.z - track.lastBeamPosition.z) > 1e-4f)
					{
						float value[3]{ position.x, position.y, position.z };
						void* args[]{ value };
						InvokeOk(track.transform, g_api.methods.transformSetPosition, args);
						track.lastBeamPosition = position;
					}
				}
			}
			UpdateSyntheticBeamVisual(track, color, intensity, enabled, pulse);
		}
	}

	void ApplyKeyboardMovement(float deltaTime)
	{
		if (!g_keyboardEnabled.load(std::memory_order_relaxed)) return;
		if (!KeyHeld(VK_CONTROL)) return;
		int dx = 0, dy = 0, dz = 0;
		if (KeyHeld(VK_LEFT)) --dx;
		if (KeyHeld(VK_RIGHT)) ++dx;
		if (KeyHeld(VK_UP)) ++dz;
		if (KeyHeld(VK_DOWN)) --dz;
		if (KeyHeld(VK_PRIOR)) ++dy;
		if (KeyHeld(VK_NEXT)) --dy;
		if (!dx && !dy && !dz) return;
		const float speed = KeyHeld(VK_SHIFT) ? 12.0f : 3.0f;
		const int id = g_selectedTrackId.load(std::memory_order_relaxed);
		if (!id) return;
		std::lock_guard<std::mutex> lock(g_mutex);
		Track* track = nullptr;
		for (Track& candidate : g_tracks) if (candidate.id == id) { track = &candidate; break; }
		if (!track || !track->resolved) return;
		const Vec3 delta{ dx * speed * deltaTime, dy * speed * deltaTime, dz * speed * deltaTime };
		if (!track->keys.empty())
		{
			const double time = CurrentApplyTimeLocked();
			Key* best = &track->keys.front();
			for (Key& key : track->keys) if (fabs(key.time - time) < fabs(best->time - time)) best = &key;
			best->position.x += delta.x;
			best->position.y += delta.y;
			best->position.z += delta.z;
			g_keyboardRevision.fetch_add(1, std::memory_order_relaxed);
			g_appliedPose.erase(track->id);
			return;
		}
		for (LightInfo& light : g_lights)
		{
			if (light.id != track->id || !light.transform) continue;
			if (!IsAlive(light.transform)) break;
			Vec3 position;
			if (!ReadVec3(g_api.methods.transformGetPosition, light.transform, position)) break;
			position.x += delta.x;
			position.y += delta.y;
			position.z += delta.z;
			float values[3]{ position.x, position.y, position.z };
			void* args[]{ values };
			InvokeOk(light.transform, g_api.methods.transformSetPosition, args);
			light.position = position;
			g_keyboardRevision.fetch_add(1, std::memory_order_relaxed);
			break;
		}
	}

	void RestorePoseLocked()
	{
		for (Track& track : g_tracks)
		{
			if (!track.resolved) continue;
			const auto snapshot = g_snapshots.find(track.id);
			if (snapshot == g_snapshots.end() || !snapshot->second.valid) continue;
			const Snapshot& saved = snapshot->second;
			if (track.transform && g_api.methods.transformSetPosition && g_api.methods.transformSetRotation)
			{
				float position[3]{ saved.position.x, saved.position.y, saved.position.z };
				void* positionArgs[]{ position };
				InvokeOk(track.transform, g_api.methods.transformSetPosition, positionArgs);
				float rotation[4]{ saved.rotation.x, saved.rotation.y, saved.rotation.z, saved.rotation.w };
				void* rotationArgs[]{ rotation };
				InvokeOk(track.transform, g_api.methods.transformSetRotation, rotationArgs);
			}
			if (track.component && g_api.methods.behaviourSetEnabled)
			{
				bool enabled = saved.enabled;
				void* args[]{ &enabled };
				InvokeOk(track.component, g_api.methods.behaviourSetEnabled, args);
			}
			g_appliedPose.erase(track.id);
			g_appliedStatic.erase(track.id);
		}
	}

	bool RestoreLightSnapshot(const LightInfo& light, const Snapshot& saved)
	{
		const auto* info = &light;
		bool ok = true;
		if (info->component && g_api.methods.lightSetColor)
		{
			float color[4]{ saved.color.r, saved.color.g, saved.color.b, saved.color.a };
			void* args[]{ color };
			ok = InvokeOk(info->component, g_api.methods.lightSetColor, args) && ok;
		}
		if (info->component && g_api.methods.lightSetIntensity)
		{
			float value = saved.intensity;
			void* args[]{ &value };
			ok = InvokeOk(info->component, g_api.methods.lightSetIntensity, args) && ok;
		}
		if (info->component && g_api.methods.lightSetRange)
		{
			float value = saved.range;
			void* args[]{ &value };
			ok = InvokeOk(info->component, g_api.methods.lightSetRange, args) && ok;
		}
		if (info->component && g_api.methods.lightSetSpotAngle)
		{
			float value = saved.angle;
			void* args[]{ &value };
			ok = InvokeOk(info->component, g_api.methods.lightSetSpotAngle, args) && ok;
		}
		if (info->transform && g_api.methods.transformSetPosition && g_api.methods.transformSetRotation)
		{
			float position[3]{ saved.position.x, saved.position.y, saved.position.z };
			void* positionArgs[]{ position };
			ok = InvokeOk(info->transform, g_api.methods.transformSetPosition, positionArgs) && ok;
			float rotation[4]{ saved.rotation.x, saved.rotation.y, saved.rotation.z, saved.rotation.w };
			void* rotationArgs[]{ rotation };
			ok = InvokeOk(info->transform, g_api.methods.transformSetRotation, rotationArgs) && ok;
		}
		if (info->component && g_api.methods.behaviourSetEnabled)
		{
			bool enabled = saved.enabled;
			void* args[]{ &enabled };
			ok = InvokeOk(info->component, g_api.methods.behaviourSetEnabled, args) && ok;
		}
		return ok;
	}

	void RestoreAllLocked()
	{
		Log("[LTM] reset begin snapshots=%zu created=%zu", g_snapshots.size(), g_createdIds.size());
		size_t restoredSnapshots = 0;
		for (const auto& entry : g_snapshots)
		{
			const Snapshot& saved = entry.second;
			if (!saved.valid) continue;
			const auto beam = g_stageBeams.find(entry.first);
			if (beam != g_stageBeams.end() && !StageLeaseCurrent(beam->second)) continue;
			const LightInfo* info = FindLightLocked(entry.first);
			if (!info) continue;
			// 场景切换后旧快照可能指向已销毁对象：必须先确认存活再写。
			if (info->component && !IsAlive(info->component)) continue;
			if (info->transform && !IsAlive(info->transform)) continue;
			if (RestoreLightSnapshot(*info, saved)) ++restoredSnapshots;
		}
		for (auto it = g_stageBeams.begin(); it != g_stageBeams.end();)
			DetachStageBeamLocked((it++)->first);
		Log("[LTM] reset snapshots restored=%zu", restoredSnapshots);
		g_snapshots.clear();
		g_appliedStatic.clear();
		g_appliedPose.clear();
		// 人物打光与灯位标记的清理不在锁内做：只置标志，由主线程下一帧处理。
		g_actorEnabledRequest.store(false, std::memory_order_relaxed);
		g_actorRestoreRequest.store(true, std::memory_order_relaxed);
		// 多人独立补光：只 disable 自建灯（下面统一关灯会覆盖），并清空角色表。
		DisableActorMultiOnResetLocked();
		// 调用方已持有 g_mutex（Tick/Shutdown）；这里绝不能再次 lock 同一把
		// std::mutex，否则 reset/shutdown 会自锁。RestoreAllLocked 只在主线程调用。
		if (g_sceneOverride.exchange(false, std::memory_order_relaxed))
		{
			Log("[LTM] reset restoring scene lights");
			SetSceneLightsEnabledLocked(true);
		}
		if (g_ambientDim.exchange(false, std::memory_order_relaxed))
		{
			Log("[LTM] reset restoring ambient");
			ApplyAmbientDimLocked(false);
		}
		g_markersEnabled.store(false, std::memory_order_relaxed);
		g_markersClearRequest.store(true, std::memory_order_relaxed);
		Log("[LTM] reset markers clear requested");
		if (g_autotoolsRegistered && g_autotoolsRegistry.unregisterOwner)
		{
			g_autotoolsRegistry.unregisterOwner(g_autotoolsRegistry.context, "gakultm");
			g_autotoolsRegistered = false;
		}
		if (g_actorEntryRegistered && g_actorEntryService.unregisterEntry)
		{
			g_actorEntryService.unregisterEntry(g_actorEntryService.context, GAKU_ACTOR_ENTRY_AFTER);
			g_actorEntryRegistered = false;
		}
		// Reset/Shutdown are deliberately non-destructive. Object.Destroy has
		// repeatedly appeared in the historical GameAssembly+0x94099b crash path;
		// deferred GCHandle release does not establish that Destroy itself is safe.
		// Disable plugin-created lights and retain their objects/roots for reuse or
		// process exit. Explicit per-light deletion remains a separate user action.
		g_createQueue.clear();
		g_deleteQueue.clear();
		g_disableQueue.clear();
		size_t disabledCreated = 0;
		for (LightInfo& info : g_lights)
		{
			if (!g_createdIds.count(info.id)) continue;
			if (!info.component || !IsAlive(info.component)) continue;
			if (g_api.methods.behaviourSetEnabled)
			{
				bool disabled = false;
				void* args[]{ &disabled };
				if (InvokeOk(info.component, g_api.methods.behaviourSetEnabled, args))
					info.enabled = false;
			}
			if (info.beamSynthetic && info.beamObject && g_api.methods.setActive && IsAlive(info.beamObject))
			{
				bool hidden = false;
				void* hiddenArgs[]{ &hidden };
				InvokeOk(info.beamObject, g_api.methods.setActive, hiddenArgs);
			}
			++disabledCreated;
		}
		Log("[LTM] reset/shutdown: disabled %zu created light(s); Object.Destroy skipped", disabledCreated);
		Log("[LTM] reset done");
	}

	// -------------------------------------------------------------- transport
	// GakuMotion knows each loaded actor's character code and display name; reuse that
	// mapping instead of inventing names from slot order. Entries look like
	// {"token":101,"label":"… (hski) · 1","character":"hski","displayName":"花海咲季",…}.
	void UpdateMotionActorNames(const std::string& response)
	{
		std::unordered_map<std::string, std::string> found;
		size_t cursor = 0;
		while ((cursor = response.find("\"character\":\"", cursor)) != std::string::npos)
		{
			const size_t codeBegin = cursor + 13;
			const size_t codeEnd = response.find('"', codeBegin);
			if (codeEnd == std::string::npos || codeEnd <= codeBegin || codeEnd - codeBegin > 12) { cursor = codeBegin; continue; }
			const size_t nameAt = response.find("\"displayName\":\"", codeEnd);
			if (nameAt != std::string::npos && nameAt - codeEnd < 256)
			{
				const size_t valueBegin = nameAt + 15;
				const size_t valueEnd = response.find('"', valueBegin);
				if (valueEnd != std::string::npos && valueEnd > valueBegin && valueEnd - valueBegin <= 64)
					found[response.substr(codeBegin, codeEnd - codeBegin)] = response.substr(valueBegin, valueEnd - valueBegin);
			}
			cursor = codeEnd;
		}
		// formation slots also carry the actor's Unity InstanceID, which is how LTM can
		// match its own CampusActorController to the right idol without guessing order.
		std::unordered_map<int, std::string> byInstance;
		cursor = 0;
		while ((cursor = response.find("\"actorInstanceId\":", cursor)) != std::string::npos)
		{
			const size_t numberBegin = cursor + 18;
			char* end = nullptr;
			const long long value = std::strtoll(response.c_str() + numberBegin, &end, 10);
			if (!end || end == response.c_str() + numberBegin) { cursor = numberBegin; continue; }
			const size_t codeAt = response.find("\"character\":\"", static_cast<size_t>(end - response.c_str()));
			if (codeAt != std::string::npos && codeAt - static_cast<size_t>(end - response.c_str()) < 120)
			{
				const size_t codeBegin = codeAt + 13;
				const size_t codeEnd = response.find('"', codeBegin);
				if (codeEnd != std::string::npos && codeEnd > codeBegin && codeEnd - codeBegin <= 12 && value != 0)
					byInstance[static_cast<int>(value)] = response.substr(codeBegin, codeEnd - codeBegin);
			}
			cursor = static_cast<size_t>(end - response.c_str());
		}
		if (found.empty() && byInstance.empty()) return;
		std::lock_guard<std::mutex> lock(g_actorMultiMutex);
		if (!found.empty()) g_actorNameByCode = std::move(found);
		if (!byInstance.empty()) g_actorCharacterByInstance = std::move(byInstance);
	}

	bool QueryMotionState(Transport& out);

	// Character names come from GakuMotion's actor list, which is only fetched on demand.
	// Ask at most every 2 s, and only while some recognised actor still lacks a name.
	void RefreshActorNamesFromMotion()
	{
		static ULONGLONG last = 0;
		const ULONGLONG now = GetTickCount64();
		if (now - last < 2000) return;
		bool need = false;
		{
			std::lock_guard<std::mutex> lock(g_actorMultiMutex);
			for (const ActorTrack& track : g_actors)
			{
				if (track.character.empty() || !g_actorNameByCode.count(track.character))
				{
					need = true;
					break;
				}
			}
		}
		if (!need) return;
		last = now;
		Transport unused;
		// Fills g_actorNameByCode through UpdateMotionActorNames; the transport copy is ignored.
		QueryMotionState(unused);
	}

	bool QueryMotionState(Transport& out)
	{
		const auto now = std::chrono::steady_clock::now();
		const bool wantsRefresh = !g_motionReady ||
			(g_lastMotionServiceRefresh.time_since_epoch().count() != 0 &&
			 now - g_lastMotionServiceRefresh > std::chrono::seconds(10));
		if (wantsRefresh && g_host && g_host->queryService)
		{
			GakuWebPanelServiceV1 panel{};
			const GakuStatus queryStatus = g_host->queryService(g_host->hostContext, "gakumotion.web-panel/v1",
				GAKU_WEB_PANEL_VERSION, sizeof(panel), &panel);
			if (queryStatus == GAKU_OK && panel.handleMessage)
			{
				g_motionPanel = panel;
				g_motionReady = true;
				g_lastMotionServiceRefresh = now;
				Log("[LTM] gakumotion panel connected");
			}
			else
			{
				g_motionReady = false;
				if (GetTickCount64() - g_lastMotionFailureLog > 5000)
				{
					g_lastMotionFailureLog = GetTickCount64();
					Log("[LTM] gakumotion service query status=%d", static_cast<int>(queryStatus));
				}
				return false;
			}
		}
		if (!g_motionReady || !g_motionPanel.handleMessage) return false;
		static std::atomic<int> requestId{ 1 };
		const std::string request = "{\"v\":1,\"type\":\"request\",\"id\":" +
			std::to_string(requestId.fetch_add(1)) + ",\"method\":\"state.get\",\"params\":{}}";
		uint32_t required = 0;
		GakuStatus status = g_motionPanel.handleMessage(g_motionPanel.context, request.c_str(), 0, nullptr, &required);
		// state.get 是完整快照（含曲库），实测约 1.1 MB；上限放宽到 16 MB。
		if (status == GAKU_E_SIZE && required > 0 && required <= 16u * 1024u * 1024u)
		{
			static std::vector<char> buffer;
			buffer.assign(static_cast<size_t>(required) + 1, 0);
			status = g_motionPanel.handleMessage(g_motionPanel.context, request.c_str(),
				static_cast<uint32_t>(buffer.size()), buffer.data(), &required);
			if (status == GAKU_OK)
			{
				const std::string response(buffer.data());
				g_lastMotionServiceRefresh = now;
				UpdateMotionActorNames(response);
				const size_t position = response.find("\"player\"");
				if (position == std::string::npos) return false;
				const size_t brace = response.find('{', position);
				if (brace == std::string::npos) return false;
				Json player;
				JsonParser parser(response.c_str() + brace);
				if (!parser.Parse(player) || player.kind != Json::Object) return false;
				const Json* state = player.Get("state");
				const Json* time = player.Get("time");
				const Json* duration = player.Get("duration");
				const Json* speed = player.Get("speed");
				if (!state || state->kind != Json::String || !time || time->kind != Json::Number ||
					!std::isfinite(time->number)) return false;
				out.available = true;
				out.state = state->Str("unknown");
				out.playing = out.state == "playing";
				out.time = time->Num(0);
				out.duration = duration ? duration->Num(0) : 0;
				out.speed = speed ? speed->Num(1) : 1;
				return true;
			}
		}
		// 调用失败：丢掉缓存的服务表，下次重新查询（GakuMotion 重开面板后旧 context 会失效）
		g_motionReady = false;
		g_lastMotionServiceRefresh = std::chrono::steady_clock::time_point{};
		if (GetTickCount64() - g_lastMotionFailureLog > 5000)
		{
			g_lastMotionFailureLog = GetTickCount64();
			Log("[LTM] gakumotion state.get failed status=%d required=%u", static_cast<int>(status), required);
		}
		return false;
	}

	void AcceptTransportSampleLocked(const Transport& fresh)
	{
		// Manual preview survives repeated polling of the same paused position.
		// Playback, seeks and transport state changes reclaim the timeline.
		if (!g_hasTransportSample || fresh.playing || fresh.time != g_transport.time ||
			fresh.stageClock != g_transport.stageClock || fresh.state != g_transport.state || fresh.duration != g_transport.duration)
			g_previewValid = false;
		webClock.sample(fresh.time,fresh.speed,fresh.playing && !fresh.nativeClock,GetTickCount64());
        g_transport = fresh;
		g_hasTransportSample = true;
	}

	bool DecodeMotionClock(const GakuMotionClockSnapshotV1& snapshot, Transport& transport)
	{
		// PlaybackState ordering in GakuMotion clock ABI v1, including fork-v5.0.13.
		static constexpr const char* states[] = { "stopped", "playing", "paused", "preview" };
		if (snapshot.abiVersion != GAKU_MOTION_CLOCK_VERSION || snapshot.structSize != sizeof(snapshot) ||
			snapshot.playbackState >= 4 || !std::isfinite(snapshot.currentTimeSeconds) ||
			!std::isfinite(snapshot.timelineDurationSeconds) || !std::isfinite(snapshot.playbackSpeed)) return false;
		transport.available = true;
		transport.nativeClock = true;
		transport.state = states[snapshot.playbackState];
		transport.playing = snapshot.playbackState == 1;
		transport.time = snapshot.currentTimeSeconds;
		transport.duration = snapshot.timelineDurationSeconds;
		transport.speed = snapshot.playbackSpeed;
		return true;
	}

	bool QueryNativeMotionClock(Transport& transport, std::chrono::steady_clock::time_point now)
	{
		static GakuMotionClockServiceV1 clock{};
		static std::chrono::steady_clock::time_point retryAt{};
		if (!clock.getSnapshot && g_host && g_host->queryService && now >= retryAt)
		{
			retryAt = now + std::chrono::seconds(2);
			GakuMotionClockServiceV1 candidate{};
			if (g_host->queryService(g_host->hostContext, GAKU_SERVICE_MOTION_CLOCK,
				GAKU_MOTION_CLOCK_VERSION, sizeof(candidate), &candidate) == GAKU_OK &&
				candidate.abiVersion == GAKU_MOTION_CLOCK_VERSION && candidate.structSize >= sizeof(candidate))
				clock = candidate;
		}
		if (!clock.getSnapshot) return false;
		GakuMotionClockSnapshotV1 snapshot{};
		if (clock.getSnapshot(clock.context, &snapshot) == GAKU_OK && DecodeMotionClock(snapshot, transport))
		{
			RefreshLibraryTempo(snapshot.audioFilePath);
			return true;
		}
		clock = {};
		retryAt = now + std::chrono::seconds(2);
		return false;
	}

	void PollTransport()
    {
        if (useStageClock.load()) {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (stageLoaded() && std::isfinite(stageNow.timeSeconds)) {
                Transport fresh;
                fresh.stageClock=fresh.nativeClock=fresh.available=true;
                fresh.playing=stagePlaying;
                fresh.time=std::clamp(stageNow.timeSeconds,0.f,stageNow.durationSeconds);
                fresh.duration=stageNow.durationSeconds;
                fresh.state=stagePlaying?"playing":"paused";
                AcceptTransportSampleLocked(fresh);
            } else {
                g_transport.available=g_transport.playing=false;
                g_transport.state="unavailable";
            }
            return;
        }
		const auto now = std::chrono::steady_clock::now();
		Transport native;
		if (QueryNativeMotionClock(native, now))
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			AcceptTransportSampleLocked(native);
			return;
		}
		// A failed native read must try the fallback immediately, even after a recent Web poll.
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			if (!g_transport.nativeClock && now - g_lastTransportPoll < std::chrono::milliseconds(400)) return;
		}
		g_lastTransportPoll = now;
		Transport fresh;
		const bool ok = QueryMotionState(fresh);
		std::lock_guard<std::mutex> lock(g_mutex);
		if (ok)
		{
			AcceptTransportSampleLocked(fresh);
		}
		else
		{
			g_transport.available = false;
			g_transport.playing = false;
			g_transport.state = "unavailable";
		}
	}

	// ---------------------------------------------------------------- presets
	std::string SanitizeName(const std::string& value)
	{
		std::string out;
		for (char c : value)
		{
			if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
				out += '_';
			else out += c;
		}
		while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
		while (!out.empty() && out.back() == ' ') out.pop_back();
		if (out.size() > 64)
		{
			out.resize(64);
			while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
		}
		return out;
	}

	std::string TracksToJsonLocked()
	{
		std::string out = "{\"follow\":";
		out += g_follow ? "true" : "false";
		out += ",\"tracks\":[";
		for (size_t index = 0; index < g_tracks.size(); ++index)
		{
			const Track& track = g_tracks[index];
			if (index) out += ',';
			out += "{\"id\":" + std::to_string(track.id);
			out += ",\"name\":\"" + JsonEscape(track.name) + "\"";
			out += ",\"path\":\"" + JsonEscape(track.path) + "\"";
			out += (track.stageOwned || HasStageBeamLocked(track.id)) ? ",\"stageOwned\":true" : ",\"stageOwned\":false";
			out += ",\"resolved\":";
			out += track.resolved ? "true" : "false";
			out += ",\"bind\":\"" + JsonEscape(track.bindStatus) + "\"";
			out += ",\"bindNote\":\"" + JsonEscape(track.bindNote) + "\"";
			out += ",\"enabled\":";
			out += track.enabled ? "true" : "false";
			out += ",\"color\":[" + JsonNumber(track.color.r) + "," + JsonNumber(track.color.g) + "," + JsonNumber(track.color.b) + "]";
			out += ",\"intensity\":" + JsonNumber(track.intensity);
			out += ",\"range\":" + JsonNumber(track.range);
			out += ",\"angle\":" + JsonNumber(track.angle);
			out += ",\"keys\":[";
			for (size_t keyIndex = 0; keyIndex < track.keys.size(); ++keyIndex)
			{
				const Key& key = track.keys[keyIndex];
				if (keyIndex) out += ',';
				out += "{\"t\":" + JsonNumber(key.time, 17);
				out += ",\"en\":";
				out += key.enabled ? "true" : "false";
				if (key.hasPosition)
					out += ",\"pos\":[" + JsonNumber(key.position.x) + "," + JsonNumber(key.position.y) + "," + JsonNumber(key.position.z) + "]";
				if (key.hasRotation)
					out += ",\"rot\":[" + JsonNumber(key.rotation.x) + "," + JsonNumber(key.rotation.y) + "," + JsonNumber(key.rotation.z) + "]";
				out += ",\"color\":[" + JsonNumber(key.color.r) + "," + JsonNumber(key.color.g) + "," + JsonNumber(key.color.b) + "]";
				out += ",\"int\":" + JsonNumber(key.intensity);
				if (key.range >= 0) out += ",\"range\":" + JsonNumber(key.range);
				if (key.angle >= 0) out += ",\"angle\":" + JsonNumber(key.angle);
				out += '}';
			}
			out += "]}";
		}
		out += "]}";
		return out;
	}

	bool ReadVector3(const Json* value, Vec3& out)
	{
		if (!value || value->kind != Json::Array || value->array.size() < 3) return false;
		out = Vec3{ static_cast<float>(value->array[0].Num()),
			static_cast<float>(value->array[1].Num()),
			static_cast<float>(value->array[2].Num()) };
		return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
	}

	bool TracksFromJson(const Json& root, std::vector<Track>& tracks, bool& follow, std::string* limitError = nullptr)
	{
		if (root.kind != Json::Object) return false;
		const Json* list = root.Get("tracks");
		if (!list || list->kind != Json::Array) return false;
		if (list->array.size() > 256)
		{
			if (limitError) *limitError = "灯光轨道超过 256 条";
			return false;
		}
		std::vector<Track> parsed;
		parsed.reserve(list->array.size());
		for (const Json& item : list->array)
		{
			if (item.kind != Json::Object) continue;
			Track track;
			if (const Json* id = item.Get("id")) track.id = static_cast<int>(id->Num());
			if (const Json* owned = item.Get("stageOwned")) track.stageOwned = owned->AsBool(false);
			if (const Json* name = item.Get("name")) track.name = name->Str();
			if (const Json* path = item.Get("path")) track.path = path->Str();
			if (track.name.empty() && track.id == 0) continue;
			if (const Json* enabled = item.Get("enabled")) track.enabled = enabled->AsBool(true);
			Vec3 color;
			if (const Json* value = item.Get("color"))
				if (ReadVector3(value, color)) track.color = Color{ color.x, color.y, color.z, 1 };
			if (const Json* value = item.Get("intensity")) track.intensity = static_cast<float>(value->Num(1));
			if (const Json* value = item.Get("range")) track.range = static_cast<float>(value->Num(10));
			if (const Json* value = item.Get("angle")) track.angle = static_cast<float>(value->Num(45));
			if (const Json* keys = item.Get("keys"))
			{
				if (keys->kind == Json::Array)
				{
					if (keys->array.size() > 4096)
					{
						if (limitError) *limitError = "灯光轨道超过 4096 个关键帧" + (track.name.empty() ? std::string() : "（" + track.name + "）");
						return false;
					}
					for (const Json& keyValue : keys->array)
					{
						if (keyValue.kind != Json::Object) continue;
						Key key;
						const Json* time = keyValue.Get("t");
						if (!time) continue;
						key.time = time->Num();
						if (!std::isfinite(key.time) || key.time < 0 || key.time > 36000) continue;
						if (const Json* value = keyValue.Get("range"); value && value->Num(-1) >= 0)
							key.range = static_cast<float>(std::clamp(value->Num(), 0.001, 1000.0));
						if (const Json* value = keyValue.Get("angle"); value && value->Num(-1) >= 0)
							key.angle = static_cast<float>(std::clamp(value->Num(), 1.0, 179.0));
						if (const Json* value = keyValue.Get("en")) key.enabled = value->AsBool(true);
						key.hasPosition = keyValue.Get("pos") != nullptr;
						key.hasRotation = keyValue.Get("rot") != nullptr;
						ReadVector3(keyValue.Get("pos"), key.position);
						ReadVector3(keyValue.Get("rot"), key.rotation);
						Vec3 keyColor;
						if (ReadVector3(keyValue.Get("color"), keyColor))
							key.color = Color{ keyColor.x, keyColor.y, keyColor.z, 1.0f };
						if (const Json* value = keyValue.Get("int"))
							key.intensity = std::clamp(static_cast<float>(value->Num()), 0.0f, 100.0f);
						track.keys.push_back(key);
					}
				}
			}
			// Keep the final entry in file order for each exact timestamp.
			std::stable_sort(track.keys.begin(), track.keys.end(), [](const Key& a, const Key& b) { return a.time < b.time; });
			const auto firstDuplicate = std::unique(track.keys.rbegin(), track.keys.rend(),
				[](const Key& a, const Key& b) { return a.time == b.time; });
			track.keys.erase(track.keys.begin(), firstDuplicate.base());

			track.intensity = std::max(0.0f, std::min(100.0f, track.intensity));
			track.range = std::max(0.1f, std::min(200.0f, track.range));
			track.angle = std::max(1.0f, std::min(179.0f, track.angle));
			parsed.push_back(std::move(track));
		}
		if (const Json* value = root.Get("follow")) follow = value->AsBool(false);
		tracks = std::move(parsed);
		return true;
	}

	constexpr size_t kPresetFileLimit = 4u * 1024u * 1024u;

	bool WritePresetFile(const std::wstring& path, const std::string& payload)
	{
		static std::atomic<unsigned long> serial{0};
		const std::wstring temporary = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
			std::to_wstring(serial.fetch_add(1, std::memory_order_relaxed)) + L".tmp";
		const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
			FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE) return false;
		const DWORD length = static_cast<DWORD>(payload.size());
		DWORD written = 0;
		const bool saved = WriteFile(file, payload.data(), length, &written, nullptr) && written == length && FlushFileBuffers(file);
		const bool closed = CloseHandle(file) != 0;
		if (saved && closed && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			return true;
		DeleteFileW(temporary.c_str());
		return false;
	}

	std::wstring PresetPath(const std::string& name)
	{
		const std::string safe = SanitizeName(name);
		if (safe.empty()) return {};
		const std::wstring wide = WideFromUtf8(safe);
		if (wide.empty()) return {};
		std::filesystem::path path(g_presetDir);
		path /= std::wstring(wide + L".json");
		return path.wstring();
	}

	std::string LightsToJsonLocked()
	{
		const size_t limit = std::min<size_t>(g_lights.size(), 48);
		std::string out = "{\"revision\":" + std::to_string(g_scanRevision) +
			",\"total\":" + std::to_string(g_lights.size()) +
			",\"truncated\":" + (g_lights.size() > limit ? "true" : "false") +
			",\"lights\":[";
		for (size_t index = 0; index < limit; ++index)
		{
			const LightInfo& light = g_lights[index];
			if (index) out += ',';
			out += "{\"id\":" + std::to_string(light.id);
			out += ",\"created\":";
			out += g_createdIds.count(light.id) ? "true" : "false";
			out += IsStageFixtureLocked(light.id) ? ",\"stageNative\":true" : ",\"stageNative\":false";
			out += ",\"name\":\"" + JsonEscape(light.name) + "\"";
			out += ",\"path\":\"" + JsonEscape(light.path) + "\"";
			out += ",\"type\":" + std::to_string(light.type);
			out += ",\"enabled\":";
			out += light.enabled ? "true" : "false";
			out += ",\"active\":";
			out += light.active ? "true" : "false";
			out += ",\"intensity\":" + JsonNumber(light.intensity);
			out += ",\"range\":" + JsonNumber(light.range);
			out += ",\"angle\":" + JsonNumber(light.angle);
			out += ",\"color\":[" + JsonNumber(light.color.r) + "," + JsonNumber(light.color.g) + "," + JsonNumber(light.color.b) + "]";
			out += ",\"pos\":[" + JsonNumber(light.position.x) + "," + JsonNumber(light.position.y) + "," + JsonNumber(light.position.z) + "]";
			out += ",\"rot\":[" + JsonNumber(light.euler.x) + "," + JsonNumber(light.euler.y) + "," + JsonNumber(light.euler.z) + "]}";
		}
		out += "]}";
		return out;
	}

	// ------------------------------------------------------------- web panel
	GakuStatus WebGetAssets(void*, GakuWebPanelAssetsV1* output)
	{
		if (!output) return GAKU_E_INVALID_ARGUMENT;
		output->abiVersion = GAKU_WEB_PANEL_VERSION;
		output->structSize = sizeof(GakuWebPanelAssetsV1);
		output->assetsDir = g_assetsDir.c_str();
		output->entryPath = kEntry;
		output->virtualHost = kHost;
		return GAKU_OK;
	}

	void WebOnShow(void*)
	{
		g_panelVisible.store(true, std::memory_order_relaxed);
		// 不再自动扫描：实测“开面板 + 立即扫描”会卡死（即使只有 14 盏灯）。
		// 需要扫描时由用户点「重新扫描」或在安全时机手动触发。
		Log("[LTM] panel shown (auto-scan disabled)");
	}

	void WebOnHide(void*)
	{
		g_panelVisible.store(false, std::memory_order_relaxed);
	}

	void WebOnTick(void*) {}
	void WebOnShutdown(void*) {}

	void WebSetSink(void*, GakuWebPanelEventSink sink, void* userData)
	{
		g_sink = sink;
		g_sinkUser = userData;
	}

	std::string StateJson()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		const bool playing = g_transport.available && g_transport.playing;
		const double duration = g_transport.available ? g_transport.duration : 0;
		const double time = g_transport.available ? g_transport.time : 0;
		std::string out = "{\"version\":\""; out += kLtmVersion; out += "\",\"follow\":";
		out += g_follow ? "true" : "false";
		out += ",\"available\":";
		out += g_transport.available ? "true" : "false";
		out += ",\"playing\":";
		out += playing ? "true" : "false";
		out += ",\"state\":\"" + JsonEscape(g_transport.state) + "\"";
		out += ",\"time\":" + JsonNumber(time, 9);
		out += ",\"duration\":" + JsonNumber(duration, 9);
		out += ",\"speed\":" + JsonNumber(g_transport.speed, 6);
		out += ",\"previewTime\":" + JsonNumber(CurrentApplyTimeLocked(), 9);
		const char* source = !g_follow ? "off" :
			(g_previewValid && !playing) ? "preview" :
			g_transport.available ? (g_transport.stageClock ? "gakustage" : "gakumotion") : g_hasTransportSample ? "held" : "waiting";
		out += ",\"clockSource\":\"" + std::string(source) + "\"";
		out += ",\"scanRevision\":" + std::to_string(g_scanRevision);
		out += ",\"trackRevision\":" + std::to_string(g_trackRevision);
		out += ",\"renderFrameActive\":";
		out += g_renderFrameActive.load(std::memory_order_relaxed) ? "true" : "false";
		out += ",\"canCreate\":";
		out += (g_api.objectNew && g_api.stringNew && g_api.methods.goCtor && g_api.methods.addComponent) ? "true" : "false";
		out += ",\"gain\":" + JsonNumber(g_gain.load(std::memory_order_relaxed));
		out += ",\"lightLimit\":" + std::to_string(g_lightLimit.load(std::memory_order_relaxed));
		out += ",\"lightCount\":" + std::to_string(g_createdIds.size() + g_createQueue.size());
		out += ",\"rigDistance\":" + JsonNumber(g_rigDistance.load(std::memory_order_relaxed));
		out += ",\"ambientDim\":";
		out += g_ambientDim.load(std::memory_order_relaxed) ? "true" : "false";
		out += ",\"sceneOverride\":";
		out += g_sceneOverride.load(std::memory_order_relaxed) ? "true" : "false";
		out += ",\"beams\":";
		out += g_beamsAllowed.load(std::memory_order_relaxed) ? "true" : "false";
		out += ",\"cleanLightMode\":";
		out += g_cleanLightMode.load(std::memory_order_relaxed) ? "true" : "false";
		out += ",\"beamWidth\":" + JsonNumber(g_beamWidthScale.load(std::memory_order_relaxed), 3);
		out += ",\"beamAlpha\":" + JsonNumber(g_beamAlphaScale.load(std::memory_order_relaxed), 3);
		out += ",\"beamBpm\":" + JsonNumber(g_beamBpm.load(std::memory_order_relaxed), 5);
		out += ",\"beamBeatOffset\":" + JsonNumber(g_beamBeatOffset.load(std::memory_order_relaxed), 3);
		out += ",\"libraryTempo\":{\"valid\":";
		out += g_libraryTempo.valid ? "true" : "false";
		out += ",\"bpm\":" + JsonNumber(g_libraryTempo.bpm, 3);
		out += ",\"beatOffset\":" + JsonNumber(g_libraryTempo.beatOffsetSeconds, 4);
		out += ",\"audioSpeed\":" + JsonNumber(g_libraryTempo.audioSpeed, 4);
		out += ",\"audioOffset\":" + JsonNumber(g_libraryTempo.audioOffsetSeconds, 4);
		out += "}";
		out += ",\"keyboard\":";
		out += g_keyboardEnabled.load(std::memory_order_relaxed) ? "true" : "false";
		out += ",\"selectedId\":" + std::to_string(g_selectedTrackId.load(std::memory_order_relaxed));
		out += ",\"keyboardRevision\":" + std::to_string(g_keyboardRevision.load(std::memory_order_relaxed));
		out += ",\"markers\":";
		out += g_markersEnabled.load(std::memory_order_relaxed) ? "true" : "false";
		{
			std::lock_guard<std::mutex> infoLock(g_actorInfoMutex);
			out += ",\"actorLighting\":{\"found\":";
			out += g_actorInfoFound ? "true" : "false";
			out += ",\"enabled\":";
			out += g_actorEnabledRequest.load(std::memory_order_relaxed) ? "true" : "false";
			out += ",\"additive\":" + JsonNumber(g_actorAdditiveRequest.load(std::memory_order_relaxed));
			out += ",\"strength\":" + JsonNumber(g_actorStyleStrength.load(std::memory_order_relaxed));
			out += ",\"nativeParams\":" + std::to_string(g_actorNativeCount.load(std::memory_order_relaxed));
			out += ",\"adaptive\":" + JsonNumber(g_actorAdaptiveFactor.load(std::memory_order_relaxed), 3);
			out += ",\"rimPower\":" + JsonNumber(g_actorRimPowerRequest.load(std::memory_order_relaxed));
			out += ",\"multi\":";
			out += g_actorMultiEnabled.load(std::memory_order_relaxed) ? "true" : "false";
			out += ",\"actorCount\":" + std::to_string(g_actorCount.load(std::memory_order_relaxed));
			out += ",\"riggedActors\":" + std::to_string(g_actorRiggedCount.load(std::memory_order_relaxed));
			out += ",\"mmdRimStrength\":" + std::to_string(g_mmdRimStrength.load()) + ",\"mmdAmbient\":" + std::to_string(g_mmdAmbient.load());
			out += ",\"mmdMaterials\":";
			out += g_mmdMaterialsOn.load(std::memory_order_relaxed) ? "true" : "false";
			{
				std::lock_guard<std::mutex> multiLock(g_actorMultiMutex);
				out += ",\"actorIds\":[";
				for (size_t index = 0; index < g_actorIdSnapshot.size(); ++index)
				{
					if (index) out += ',';
					out += std::to_string(g_actorIdSnapshot[index]);
				}
				out += "],\"multiStatus\":\"" + JsonEscape(g_actorMultiStatus) + "\"";
			}
			out += ",\"status\":\"" + JsonEscape(g_actorInfoStatus) + "\"}";
		}
		out += '}';
		return out;
	}

	std::string PresetsJson()
	{
		std::string out = "{\"items\":[";
		bool first = true;
		std::error_code error;
		if (std::filesystem::is_directory(g_presetDir, error))
		{
			for (const auto& entry : std::filesystem::directory_iterator(g_presetDir, error))
			{
				if (error) break;
				if (!entry.is_regular_file()) continue;
				const std::string filename = Utf8FromWide(entry.path().filename().wstring());
				if (filename.size() < 6 || filename.substr(filename.size() - 5) != ".json") continue;
				const std::string name = filename.substr(0, filename.size() - 5);
				if (!first) out += ',';
				first = false;
				out += "{\"name\":\"" + JsonEscape(name) + "\",\"size\":" +
					std::to_string(static_cast<long long>(entry.file_size(error))) + "}";
			}
		}
		out += "]}";
		return out;
	}

	void LogBreadcrumb(const std::string& method)
	{
		// Polls alternate in an open panel. Filtering by name avoids opening the log on each poll.
		if (method == "lighting.state" || method == "lighting.lights" || method == "lighting.tracks.get" || method == "lighting.actorRigState" || method == "lighting.stage.state") return;
		Log("[LTM] panel method: %s", method.c_str());
	}

	GakuStatus WebHandleMessage(void*, const char* requestJson, uint32_t responseCapacity,
		char* responseJson, uint32_t* requiredBytes)
	{
		if (!requestJson) return GAKU_E_INVALID_ARGUMENT;
		Json request;
		if (!ParseJson(requestJson, request) || request.kind != Json::Object)
		{
			const std::string response = "{\"v\":1,\"type\":\"response\",\"id\":0,\"ok\":false,"
				"\"error\":{\"code\":\"invalid_json\",\"message\":\"请求不是合法 JSON\"}}";
			if (requiredBytes) *requiredBytes = static_cast<uint32_t>(response.size() + 1);
			if (!responseJson || responseCapacity < response.size() + 1) return GAKU_E_SIZE;
			memcpy(responseJson, response.c_str(), response.size() + 1);
			return GAKU_OK;
		}
		const long long id = static_cast<long long>(request.Get("id") ? request.Get("id")->Num() : 0);
		const std::string method = request.Get("method") ? request.Get("method")->Str() : std::string();
		LogBreadcrumb(method);
		const Json* params = request.Get("params");

		std::string result = "{}";
		bool ok = true;
		std::string errorCode;
		std::string errorMessage;

		if(method=="lighting.dmx") {
            std::lock_guard<std::mutex> lock(g_mutex);
            auto* action=params?params->Get("action"):nullptr;
            if(action){
                auto op=action->Str();
                if(!Dmx::pending.empty() || (op!="start" && op!="stop" && op!="export") ||
                   (Dmx::running && op!="stop")){ok=false;errorCode="busy";errorMessage="请先停止接收或等待操作完成";}
                else {
                    Dmx::requestedLive=params->Get("live") && params->Get("live")->AsBool();
                    Dmx::pending=op;
                }
            }
            result=R"({"running":)"+std::string(Dmx::running?"true":"false")+R"(,"busy":)"+
                (Dmx::pending.empty()?"false":"true")+R"(,"note":")"+JsonEscape(Dmx::note)+R"("})";
        }
        else if (method == "lighting.clock.select") {
            const auto* value=params?params->Get("source"):nullptr;
            if (!value || (value->Str()!="motion" && value->Str()!="stage")) {
                ok=false;errorCode="invalid_params";errorMessage="未知时钟来源";
            } else useStageClock.store(value->Str()=="stage");
        }
        else if (method == "lighting.stage.tracks") {
            std::lock_guard<std::mutex> lock(g_mutex);
            const auto* id=params?params->Get("stage"):nullptr;
            const auto* restore=params?params->Get("restore"):nullptr;
            if (!id || !restore || restore->kind!=Json::Boolean || !g_stagePanel.stock ||
                id->Str()!=g_stagePanel.stage || trackRequest || g_stagePanelCommand || !g_stageBeams.empty() ||
                (restore->AsBool()? !changedTracks : (!g_stagePanel.scene || g_stagePanel.flags.suppressed() || !g_stagePanel.flags.conflicts()))) {
                ok=false;errorCode="busy";errorMessage="请确认舞台状态并先释放已接管灯具";
            } else {
                trackRequest=StageTrackRequest{id->Str(),restore->AsBool()};
                stageNotice="等待舞台确认…";
            }
        }
        else if (method == "lighting.state")
		{
			result = StateJson();
		}
		else if (method == "lighting.file.read")
		{
			const Json* pathNode = params ? params->Get("path") : nullptr;
			const std::string path = pathNode ? pathNode->Str() : std::string();
			std::error_code ec;
			const std::filesystem::path file(WideFromUtf8(path));
			const bool exists = !path.empty() && std::filesystem::is_regular_file(file, ec);
			const auto size = exists ? std::filesystem::file_size(file, ec) : 0ull;
			if (!exists || ec || file.extension() != L".json" || size == 0 || size > (8ull << 20))
			{
				ok = false;
				errorCode = "bad_file";
				errorMessage = "请填写不超过 8 MiB 的 JSON 文件路径。";
			}
			else
			{
				std::ifstream in(file, std::ios::binary);
				std::string text(static_cast<size_t>(size), '\0');
				if (!in.read(text.data(), static_cast<std::streamsize>(size)))
				{
					ok = false;
					errorCode = "read_failed";
					errorMessage = "读取 JSON 文件失败。";
				}
				else
				{
					result = R"({"size":)" + std::to_string(size) + R"(,"text":")" + JsonEscape(text) + "\"}";
				}
			}
		}
		else if (method == "lighting.stage.state" || method == "lighting.stage.takeover" || method == "lighting.stage.release")
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			if (method == "lighting.stage.state")
			{
				unsigned heads=0,moving=0;
                for(const auto& entry:moonSaved){
                    const auto& saved=entry.second;
                    if(saved.path.find("/lightmoving-")==std::string::npos)continue;
                    ++moving;
                    if(saved.rig.pan && !saved.warned)++heads;
                }
                result = R"({"stage":")" + JsonEscape(g_stagePanel.stage) + R"(","status":")" + g_stagePanel.status +
					R"(","scene":)" + std::to_string(g_stagePanel.scene) + R"(,"stock":)" + (g_stagePanel.stock?"true":"false") +
                    R"(,"moving":)" + std::to_string(moving) + R"(,"heads":)" + std::to_string(heads) +
                    R"(,"switching":)" + (trackRequest?"true":"false") +
                    R"(,"changed":)" + std::to_string(changedTracks) +
                    R"(,"conflicts":)" + std::to_string(g_stagePanel.flags.conflicts()) +
                    R"(,"stageClock":)" + (useStageClock.load()?"true":"false") +
                    R"(,"notice":")" + JsonEscape(stageNotice) + R"(","fixtures":[)";
				for (const auto& fixture : g_stagePanel.fixtures)
				{
					if (result.back() != '[') result += ',';
					result += R"({"id":)" + std::to_string(fixture.id) + R"(,"name":")" + JsonEscape(fixture.name) +
						R"(","path":")" + JsonEscape(fixture.path) + R"(","beam":)" + (fixture.beam ? "true" : "false") +
						R"(,"leased":)" + (fixture.leased ? "true" : "false") +
						R"(,"pos":[)" + JsonNumber(fixture.pos.x) + ',' + JsonNumber(fixture.pos.y) + ',' + JsonNumber(fixture.pos.z) + ']' +
						R"(,"rot":[)" + JsonNumber(fixture.rot.x) + ',' + JsonNumber(fixture.rot.y) + ',' + JsonNumber(fixture.rot.z) + "]}";
				}
				result += R"(],"commandRevision":)" + std::to_string(g_stagePanelCommandRevision) +
					R"(,"commandError":")" + JsonEscape(g_stagePanelCommandError) + "\"}";
			}
			else
			{
				const Json* light = params ? params->Get("id") : nullptr;
				const Json* scene = params ? params->Get("scene") : nullptr;
				const auto fixture = std::find_if(g_stagePanel.fixtures.begin(), g_stagePanel.fixtures.end(),
					[&](const auto& entry) { return light && light->Num() == entry.id; });
				if (!scene || !g_stagePanel.scene || fixture == g_stagePanel.fixtures.end() ||
					scene->Num() != g_stagePanel.scene || g_stagePanelCommand || trackRequest || std::string_view(g_stagePanel.status)!="ready")
				{
					ok = false; errorCode = "stage_changed"; errorMessage = "舞台灯状态已变化，请稍后重试。";
				}
				else
				{
					g_stagePanelCommand = StagePanelCommand{method == "lighting.stage.release", g_stagePanel.scene, fixture->id};
					result = R"({"commandRevision":)" + std::to_string(g_stagePanelCommandRevision + 1) + '}';
				}
			}
		}
		else if (method == "lighting.actorRigState")
		{
			std::lock_guard<std::mutex> lock(g_actorMultiMutex);
			result = R"({"available":true,"actors":[)";
			for (size_t index = 0; index < std::min(g_actorIdSnapshot.size(), static_cast<size_t>(kMaxActorRigs)); ++index)
			{
				if (index) result += ',';
				const int id = g_actorIdSnapshot[index];
				const auto it = g_actorRigSettings.find(id);
				const auto settings = it == g_actorRigSettings.end() ? ActorRigSettings{} : it->second;
				const std::string character = index < g_actorCharacterSnapshot.size() ? g_actorCharacterSnapshot[index] : std::string();
				const auto name = g_actorNameByCode.find(character);
				result += R"({"id":)" + std::to_string(id) + R"(,"character":")" + JsonEscape(character) +
					R"(","name":")" + JsonEscape(name == g_actorNameByCode.end() ? std::string() : name->second) + R"(","rig":[)";
				for (int role = 0; role < kActorRigLightsPerActor; ++role)
				{
					if (role) result += ',';
					result += std::string(R"({"role":")") + (role == 0 ? "key" : "rim") + R"(","enabled":)" +
						(settings.enabled[role] ? "true" : "false") + R"(,"intensity":)" + JsonNumber(settings.intensity[role], 4) + '}';
				}
				result += "]}";
			}
			result += "]}";
		}
		else if (method == "lighting.lights")
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			result = LightsToJsonLocked();
		}
		else if (method == "lighting.scan")
		{
			g_scanRequested.store(true, std::memory_order_relaxed);
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.tracks.get")
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			result = TracksToJsonLocked();
		}
		else if (method == "lighting.tracks.set")
		{
			if (!params)
			{
				ok = false; errorCode = "invalid_params"; errorMessage = "缺少参数";
			}
			else
			{
				std::vector<Track> tracks;
				bool follow = false;
				if (!TracksFromJson(*params, tracks, follow, &errorMessage))
				{
					ok = false; errorCode = "invalid_params";
					if (errorMessage.empty()) errorMessage = "灯光轨道数据格式错误";
				}
				else
				{
					std::lock_guard<std::mutex> lock(g_mutex);
					tracks.erase(std::remove_if(tracks.begin(), tracks.end(), [](Track& track) {
						if (HasStageBeamLocked(track.id)) {
							track.stageOwned = true;
							return false;
						}
						return track.stageOwned || IsStageFixtureLocked(track.id) || track.path == kStageFixturePath;
					}), tracks.end());
					const bool previousFollow = g_follow;
					// 面板线程不碰 Unity：旧轨道交给主线程释放，解析也留给 Tick。
					for (Track& old : g_tracks) g_retiredTracks.push_back(std::move(old));
					g_tracks.clear();
					g_tracks = std::move(tracks);
					g_follow = follow;
					g_followFlag.store(follow, std::memory_order_relaxed);
					if (previousFollow && !follow) g_restorePose.store(true, std::memory_order_relaxed);
					++g_trackRevision;
					result = "{\"ok\":true,\"trackRevision\":" + std::to_string(g_trackRevision) + "}";
				}
			}
		}
		else if (method == "lighting.create")
		{
			if (!kCreateLightEnabled)
			{
				ok = false; errorCode = "disabled"; errorMessage = "新建灯光暂停（稳定性修复中）";
			}
			else if (!params)
			{
				ok = false; errorCode = "invalid_params"; errorMessage = "缺少参数";
			}
			else
			{
				CreateRequest request;
				if (const Json* value = params->Get("templateId")) request.templateId = static_cast<int>(value->Num());
				if (const Json* value = params->Get("kind")) request.point = value->Str("spot") == "point";
				Vec3 color;
				if (const Json* value = params->Get("color"))
					if (ReadVector3(value, color)) request.color = Color{ color.x, color.y, color.z, 1.0f };
				if (const Json* value = params->Get("intensity"))
					request.intensity = std::clamp(static_cast<float>(value->Num(2.5)), 0.0f, 100.0f);
				if (const Json* value = params->Get("range"))
					request.range = std::clamp(static_cast<float>(value->Num(14.0)), 0.1f, 200.0f);
				if (const Json* value = params->Get("angle"))
					request.angle = std::clamp(static_cast<float>(value->Num(45.0)), 1.0f, 179.0f);
				request.atCamera = params->Get("atCamera") ? params->Get("atCamera")->AsBool(true) : true;
				if (const Json* value = params->Get("position"))
				{
					if (ReadVector3(value, request.position)) request.atCamera = false;
				}
				request.rotation = EulerToQuat(Vec3{ 55.0f, 0.0f, 0.0f });
				std::lock_guard<std::mutex> lock(g_mutex);
				// The panel thread can only inspect cached lights. Queue processing checks Unity liveness.
				const int limit = g_lightLimit.load(std::memory_order_relaxed);
				const int unusedSlots = std::max(0, limit - static_cast<int>(g_createdIds.size()));
				const auto reusableSlots = std::count_if(g_lights.begin(), g_lights.end(), IsUnreservedLightLocked);
				if (g_createQueue.size() >= static_cast<size_t>(unusedSlots + reusableSlots))
				{
					ok = false; errorCode = "limit";
					errorMessage = "当前灯位上限为 " + std::to_string(limit) + "，没有可用灯位";
				}
				else
				{
					char name[64]{};
					snprintf(name, sizeof(name), "GakuLTM Light %02d", ++g_createSerial);
					request.name = name;
					g_createQueue.push_back(request);
					result = "{\"ok\":true,\"name\":\"" + JsonEscape(request.name) + "\"}";
				}
			}
		}
		else if (method == "lighting.delete")
		{
			const int id = params && params->Get("id") ? static_cast<int>(params->Get("id")->Num()) : 0;
			std::lock_guard<std::mutex> lock(g_mutex);
			if (!g_createdIds.count(id))
			{
				ok = false; errorCode = "not_created"; errorMessage = "只能删除本插件新建的灯";
			}
			else
			{
				g_deleteQueue.push_back(id);
				result = "{\"ok\":true}";
			}
		}
		else if (method == "lighting.move")
		{
			Vec3 position;
			const int id = params && params->Get("id") ? static_cast<int>(params->Get("id")->Num()) : 0;
			if (!id || !params->Get("pos") || !ReadVector3(params->Get("pos"), position))
			{
				ok = false; errorCode = "invalid_params"; errorMessage = "缺少 id 或 pos";
			}
			else
			{
				MoveRequest move;
				move.id = id;
				move.position = position;
				Vec3 rotation;
				if (params->Get("rot") && ReadVector3(params->Get("rot"), rotation))
				{
					move.hasRotation = true;
					move.rotation = rotation;
				}
				std::lock_guard<std::mutex> lock(g_mutex);
				g_moveQueue.push_back(move);
				result = "{\"ok\":true}";
			}
		}
		else if (method == "lighting.ambient")
		{
			const bool enabled = params && params->Get("enabled") ? params->Get("enabled")->AsBool(true) : true;
			if (params && params->Get("level")) g_ambientLevel.store(std::clamp(static_cast<float>(params->Get("level")->Num(0.15)), 0.0f, 2.0f), std::memory_order_relaxed);
			g_ambientDim.store(enabled, std::memory_order_relaxed);
			g_ambientDimRequest.store(enabled ? 1 : 0, std::memory_order_relaxed);
			Log("[LTM] ambient dim=%d level=%.2f", enabled ? 1 : 0, g_ambientLevel.load());
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.beams")
		{
			const bool enabled = params && params->Get("enabled") ? params->Get("enabled")->AsBool(false) : false;
			g_beamsAllowed.store(enabled, std::memory_order_relaxed);
			Log("[LTM] beams allowed=%d", enabled ? 1 : 0);
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.beamTune")
		{
			if (params && params->Get("width"))
				g_beamWidthScale.store(ClampBeamParam(static_cast<float>(params->Get("width")->Num(0.35)), 0.02f, 3.0f, 0.35f), std::memory_order_relaxed);
			if (params && params->Get("alpha"))
				g_beamAlphaScale.store(ClampBeamParam(static_cast<float>(params->Get("alpha")->Num(0.45)), 0.02f, 3.0f, 0.85f), std::memory_order_relaxed);
			if (params && params->Get("bpm"))
				g_beamBpm.store(ClampBeamParam(static_cast<float>(params->Get("bpm")->Num(128.0)), 40.0f, 260.0f, 128.0f), std::memory_order_relaxed);
			if (params && params->Get("beatOffset"))
				g_beamBeatOffset.store(ClampBeamParam(static_cast<float>(params->Get("beatOffset")->Num(0.0)), -120.0f, 120.0f, 0.0f), std::memory_order_relaxed);
			Log("[LTM] beam tune width=%.2f alpha=%.2f bpm=%.1f offset=%.3f hasBpm=%d hasOffset=%d",
				g_beamWidthScale.load(), g_beamAlphaScale.load(), g_beamBpm.load(), g_beamBeatOffset.load(),
				params && params->Get("bpm") ? 1 : 0, params && params->Get("beatOffset") ? 1 : 0);
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.sceneLights")
		{
			const bool enabled = params && params->Get("enabled") ? params->Get("enabled")->AsBool(true) : true;
			g_sceneOverride.store(enabled, std::memory_order_relaxed);
			g_sceneOverrideRequest.store(enabled ? 1 : 0, std::memory_order_relaxed);
			Log("[LTM] scene lights override request=%d", enabled ? 1 : 0);
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.rig")
		{
			const float distance = params && params->Get("distance") ? static_cast<float>(params->Get("distance")->Num(6.0)) : 6.0f;
			const std::string mode = params && params->Get("mode") ? params->Get("mode")->Str("auto") : "auto";
			g_rigDistance.store(std::clamp(distance, 1.0f, 60.0f), std::memory_order_relaxed);
			g_rigRecenterMode.store(mode == "camera" ? 1 : (mode == "actor" ? 2 : 0), std::memory_order_relaxed);
			g_rigRecenterRequest.store(std::clamp(distance, 1.0f, 60.0f), std::memory_order_relaxed);
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.gain")
		{
			const float value = params && params->Get("value") ? static_cast<float>(params->Get("value")->Num(10.0)) : 10.0f;
			g_gain.store(std::clamp(value, 0.1f, 200.0f), std::memory_order_relaxed);
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.limit")
		{
			const int value = params && params->Get("limit") ? static_cast<int>(params->Get("limit")->Num(kDefaultLightLimit)) : kDefaultLightLimit;
			g_lightLimit.store(std::clamp(value, 4, kHardMaxCreatedLights), std::memory_order_relaxed);
			Log("[LTM] light limit=%d", g_lightLimit.load());
			result = "{\"ok\":true,\"limit\":" + std::to_string(g_lightLimit.load()) + '}';
		}
		else if (method == "lighting.flash")
		{
			const double seconds = params && params->Get("seconds") ? params->Get("seconds")->Num(2.0) : 2.0;
			const float intensity = params && params->Get("intensity") ? static_cast<float>(params->Get("intensity")->Num(6.0)) : 6.0f;
			g_flashIntensity.store(std::max(0.0f, std::min(50.0f, intensity)), std::memory_order_relaxed);
			g_flashUntil.store(GetTickCount64() + static_cast<ULONGLONG>(std::clamp(seconds, 0.2, 30.0) * 1000.0), std::memory_order_relaxed);
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.keyboard")
		{
			const bool enabled = params && params->Get("enabled") ? params->Get("enabled")->AsBool(false) : false;
			g_keyboardEnabled.store(enabled, std::memory_order_relaxed);
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.select")
		{
			const int id = params && params->Get("id") ? static_cast<int>(params->Get("id")->Num()) : 0;
			g_selectedTrackId.store(id, std::memory_order_relaxed);
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.markers")
		{
			if (g_safeMode) { ok = false; errorCode = "safe_mode"; errorMessage = "安全模式已禁用灯位标记"; }
			else
			{
				const bool enabled = params && params->Get("enabled") ? params->Get("enabled")->AsBool(false) : false;
				g_markersEnabled.store(enabled, std::memory_order_relaxed);
				result = "{\"ok\":true}";
			}
		}
		else if (method == "lighting.actor")
		{
			if (!kActorLightingEnabled)
			{
				ok = false; errorCode = "disabled"; errorMessage = "人物打光暂未开放（实验功能）";
			}
			else if (g_safeMode) { ok = false; errorCode = "safe_mode"; errorMessage = "安全模式已禁用人物打光"; }
			else
			{
			// 面板线程只写原子开关，绝不在这里调用 IL2CPP。
			const bool enabled = params && params->Get("enabled") ? params->Get("enabled")->AsBool(false) : false;
			const float additive = params && params->Get("additive")
				? std::clamp(static_cast<float>(params->Get("additive")->Num(1.0)), 0.0f, 8.0f) : 1.0f;
			const float strength = params && params->Get("strength")
				? std::clamp(static_cast<float>(params->Get("strength")->Num(1.0)), 0.0f, 2.0f)
				: g_actorStyleStrength.load(std::memory_order_relaxed);
			const float rimPower = params && params->Get("rimPower")
				? std::clamp(static_cast<float>(params->Get("rimPower")->Num(3.0)), 0.1f, 16.0f)
				: g_actorRimPowerRequest.load(std::memory_order_relaxed);
			g_actorEnabledRequest.store(enabled, std::memory_order_relaxed);
			g_actorAdditiveRequest.store(additive, std::memory_order_relaxed);
			g_actorStyleStrength.store(strength, std::memory_order_relaxed);
			g_actorRimPowerRequest.store(rimPower, std::memory_order_relaxed);
			if (params && params->Get("color"))
			{
				const Json* color = params->Get("color");
				if (color->kind == Json::Array && color->array.size() >= 3)
				{
					g_actorColorR.store(std::clamp(static_cast<float>(color->array[0].Num()), 0.0f, 3.0f), std::memory_order_relaxed);
					g_actorColorG.store(std::clamp(static_cast<float>(color->array[1].Num()), 0.0f, 3.0f), std::memory_order_relaxed);
					g_actorColorB.store(std::clamp(static_cast<float>(color->array[2].Num()), 0.0f, 3.0f), std::memory_order_relaxed);
				}
			}
			else if (!enabled)
			{
				g_actorColorR.store(-1.0f, std::memory_order_relaxed);
				g_actorColorG.store(-1.0f, std::memory_order_relaxed);
				g_actorColorB.store(-1.0f, std::memory_order_relaxed);
			}
			if (!enabled) g_actorRestoreRequest.store(true, std::memory_order_relaxed);
			else g_actorResolveRequest.store(true, std::memory_order_relaxed);
			result = "{\"ok\":true}";
			}
		}
		else if (method == "lighting.mmdParams")
		{
			if (params)
			{
				if (const Json* v = params->Get("rimStrength")) g_mmdRimStrength = static_cast<float>(v->Num(g_mmdRimStrength.load()));
				if (const Json* v = params->Get("ambient")) g_mmdAmbient = static_cast<float>(v->Num(g_mmdAmbient.load()));
				if (const Json* v = params->Get("rimPower")) g_mmdRimPower = static_cast<float>(v->Num(g_mmdRimPower.load()));
				if (const Json* v = params->Get("fill")) g_mmdFillScale = static_cast<float>(v->Num(g_mmdFillScale.load()));
			}
			Log("[LTM] panel mmdParams rim=%.2f amb=%.2f", g_mmdRimStrength.load(), g_mmdAmbient.load());
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.mmdMaterials")
		{
			const bool enabled = params && params->Get("enabled") ? params->Get("enabled")->AsBool(false) : false;
			if (enabled && !g_mmdExperimental)
			{
				Log("[LTM] mmd materials: experimental disabled");
				ok = false;
				errorCode = "experimental";
				errorMessage = "实验性 MMD 材质替换未启用";
			}
			else
			{
				g_mmdMaterialsRequested.store(enabled, std::memory_order_relaxed);
				Log("[LTM] mmd materials requested=%d", enabled ? 1 : 0);
				result = "{\"ok\":true}";
			}
		}
		else if (method == "lighting.actorRigControl")
		{
			const auto* id = params ? params->Get("actorId") : nullptr;
			const auto* roleValue = params ? params->Get("role") : nullptr;
			const auto* enabled = params ? params->Get("enabled") : nullptr;
			const auto* intensity = params ? params->Get("intensity") : nullptr;
			const std::string roleName = roleValue ? roleValue->Str() : "";
			const int role = roleName == "key" ? 0 : roleName == "rim" ? 1 : -1;
			const double actorId = id ? id->Num() : 0;
			if (!(actorId >= 1 && actorId <= INT_MAX) || std::floor(actorId) != actorId || role < 0 ||
				(!enabled && !intensity) || (enabled && enabled->kind != Json::Boolean) ||
				(intensity && (intensity->kind != Json::Number || !(intensity->number >= 0 && intensity->number <= 20))))
			{
				ok = false; errorCode = "invalid_params"; errorMessage = "角色、灯位或强度无效（强度范围 0–20）";
			}
			else
			{
				std::lock_guard<std::mutex> lock(g_actorMultiMutex);
				const auto end = g_actorIdSnapshot.begin() + std::min(g_actorIdSnapshot.size(), static_cast<size_t>(kMaxActorRigs));
				const int key = static_cast<int>(actorId);
				if (std::find(g_actorIdSnapshot.begin(), end, key) == end)
				{
					ok = false; errorCode = "actor_missing"; errorMessage = "当前场景未识别该角色";
				}
				else
				{
					auto& settings = g_actorRigSettings[key];
					if (enabled) settings.enabled[role] = enabled->boolean;
					if (intensity) settings.intensity[role] = static_cast<float>(intensity->number);
				}
			}
		}
		else if (method == "lighting.actorMulti")
		{
			if (g_safeMode) { ok = false; errorCode = "safe_mode"; errorMessage = "安全模式已禁用多人打光"; }
			else
			{
				// 面板线程只写原子开关；真正的建灯/收尾在主线程 MaintainActorMulti 里做。
				const bool enabled = params && params->Get("enabled") ? params->Get("enabled")->AsBool(false) : false;
				g_actorMultiEnabled.store(enabled, std::memory_order_relaxed);
				if (!enabled) g_actorMultiResetRequest.store(true, std::memory_order_relaxed);
				else g_actorMultiResetRequest.store(false, std::memory_order_relaxed);
				result = "{\"ok\":true}";
			}
		}
		else if (method == "lighting.preview")
		{
			if (params && params->Get("time"))
			{
				std::lock_guard<std::mutex> lock(g_mutex);
				g_previewTime = params->Get("time")->Num();
				g_previewValid = true;
				result = "{\"ok\":true}";
			}
			else
			{
				ok = false; errorCode = "invalid_params"; errorMessage = "缺少 time";
			}
		}
		else if (method == "lighting.camera")
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			result = "{\"found\":";
			result += g_camera.found ? "true" : "false";
			result += ",\"pos\":[" + JsonNumber(g_camera.position.x) + "," + JsonNumber(g_camera.position.y) + "," + JsonNumber(g_camera.position.z) + "]";
			result += ",\"rot\":[" + JsonNumber(g_camera.euler.x) + "," + JsonNumber(g_camera.euler.y) + "," + JsonNumber(g_camera.euler.z) + "]";
			result += ",\"fov\":" + JsonNumber(g_camera.fov) + "}";
		}
		else if (method == "lighting.reset")
		{
			{
				std::lock_guard<std::mutex> lock(g_mutex);
				// WebView/message handler may run on a panel thread. Transfer ownership
				// of the handles to the main-thread retirement queue; never free GCHandles here.
				for (Track& old : g_tracks) g_retiredTracks.push_back(std::move(old));
				g_tracks.clear();
				// A reset supersedes queued rig work. In particular, don't let a stale
				// delete request call Object.Destroy before the reset is processed.
				g_createQueue.clear();
				g_deleteQueue.clear();
				g_disableQueue.clear();
				g_follow = false;
				g_followFlag.store(false, std::memory_order_relaxed);
				g_restorePose.store(false, std::memory_order_relaxed);
				g_previewValid = false;
				++g_trackRevision;
				++g_scanRevision;
			}
			g_fullReset.store(true, std::memory_order_relaxed);
			result = "{\"ok\":true}";
		}
		else if (method == "lighting.presets")
		{
			result = PresetsJson();
		}
		else if (method == "lighting.preset.save")
		{
			const std::string name = params && params->Get("name") ? params->Get("name")->Str() : std::string();
			const std::wstring path = PresetPath(name);
			if (path.empty()) { ok = false; errorCode = "invalid_params"; errorMessage = "预设名无效"; }
			else
			{
				std::string payload;
				{
					std::lock_guard<std::mutex> lock(g_mutex);
					payload = TracksToJsonLocked();
				}
				if (payload.size() > kPresetFileLimit)
				{
					ok = false; errorCode = "limit"; errorMessage = "预设超过 4 MiB";
				}
				else
				{
					std::error_code error;
					std::filesystem::create_directories(g_presetDir, error);
					if (error || !WritePresetFile(path, payload))
					{
						ok = false; errorCode = "io_error"; errorMessage = "无法写入预设文件";
					}
					else result = "{\"ok\":true,\"name\":\"" + JsonEscape(name) + "\"}";
				}
			}
		}
		else if (method == "lighting.preset.load")
		{
			const auto sceneAtRequest = g_lastSceneChangeTick.load(std::memory_order_relaxed);
			const std::string name = params && params->Get("name") ? params->Get("name")->Str() : std::string();
			const std::wstring path = PresetPath(name);
			std::string payload;
			if (!path.empty())
			{
				FILE* file = _wfopen(path.c_str(), L"rb");
				if (file)
				{
					char buffer[4096];
					size_t read = 0;
					while ((read = fread(buffer, 1, sizeof(buffer), file)) > 0)
					{
						if (read > kPresetFileLimit - payload.size())
						{
							payload.clear();
							errorMessage = "预设超过 4 MiB";
							break;
						}
						payload.append(buffer, read);
					}
					if (ferror(file)) payload.clear();
					fclose(file);
				}
			}
			Json parsed;
			std::vector<Track> tracks;
			bool follow = false;
			std::vector<CreateRequest> rig;
			bool parsedOk = !payload.empty() && ParseJson(payload, parsed) && TracksFromJson(parsed, tracks, follow, &errorMessage);
			float presetGain = -1.0f;
			int presetSceneOverride = -1;
			const Json* presetRig = parsedOk ? parsed.Get("rig") : nullptr;
			if (presetRig)
			{
				std::set<std::string> names;
				parsedOk = presetRig->kind == Json::Array && std::all_of(presetRig->array.begin(), presetRig->array.end(),
					[&](const Json& item) {
						const Json* name = item.Get("name");
						return name && !name->Str().empty() && names.insert(name->Str()).second;
					});
			}
			std::lock_guard<std::mutex> lock(g_mutex);
			if (parsedOk)
			{
				std::unordered_set<int> bound;
				for (auto& track : tracks)
				{
					if (!track.stageOwned && track.path != kStageFixturePath) continue;
					const LightInfo* match = nullptr;
					for (const auto& [id, lease] : g_stageBeams)
					{
						const auto* light = FindLightLocked(id);
						if (!light || light->path != track.path) continue;
						if (match) { match = nullptr; break; }
						match = light;
					}
					if (!match || !bound.insert(match->id).second)
					{
						parsedOk = false;
						errorMessage = "请先在「原生舞台灯」接管预设使用的灯具，再载入此预设。";
						break;
					}
					track.id = match->id;
					track.stageOwned = true;
					if (track.range <= 0) track.range = match->range;
					if (track.angle <= 0) track.angle = match->angle;
				}
			}
			const int lightLimit = g_lightLimit.load(std::memory_order_relaxed);
			if (parsedOk && presetRig && presetRig->array.size() > static_cast<size_t>(lightLimit))
			{
				parsedOk = false;
				errorMessage = "预设需要 " + std::to_string(presetRig->array.size()) +
					" 个灯位，当前上限为 " + std::to_string(lightLimit);
			}
			const bool sceneChanging = parsedOk && (ActorSuspendedBySceneChange() ||
				sceneAtRequest != g_lastSceneChangeTick.load(std::memory_order_relaxed));
			if (parsedOk && !sceneChanging)
			{
				if (const Json* actorJson = parsed.Get("actorLighting"); actorJson && actorJson->kind == Json::Object)
				{
					const bool actorEnabled = actorJson->Get("enabled") ? actorJson->Get("enabled")->AsBool(true) : true;
					const float additive = actorJson->Get("additive")
						? std::clamp(static_cast<float>(actorJson->Get("additive")->Num(2.0)), 0.0f, 8.0f) : 2.0f;
					const float strength = actorJson->Get("strength")
						? std::clamp(static_cast<float>(actorJson->Get("strength")->Num(1.0)), 0.0f, 2.0f) : 1.0f;
					g_actorEnabledRequest.store(actorEnabled, std::memory_order_relaxed);
					g_actorAdditiveRequest.store(additive, std::memory_order_relaxed);
					g_actorStyleStrength.store(strength, std::memory_order_relaxed);
					if (const Json* rimJson = actorJson->Get("rimPower"))
						g_actorRimPowerRequest.store(std::clamp(static_cast<float>(rimJson->Num(3.0)), 0.1f, 16.0f), std::memory_order_relaxed);
					// 预设可指定人物主光颜色；缺省时按 rig 主光颜色自动推导。
					if (const Json* colorJson = actorJson->Get("color");
						colorJson && colorJson->kind == Json::Array && colorJson->array.size() >= 3)
					{
						g_actorColorR.store(std::clamp(static_cast<float>(colorJson->array[0].Num(1.0)), 0.0f, 3.0f), std::memory_order_relaxed);
						g_actorColorG.store(std::clamp(static_cast<float>(colorJson->array[1].Num(0.9f)), 0.0f, 3.0f), std::memory_order_relaxed);
						g_actorColorB.store(std::clamp(static_cast<float>(colorJson->array[2].Num(0.8f)), 0.0f, 3.0f), std::memory_order_relaxed);
					}
					else
					{
						g_actorColorR.store(-1.0f, std::memory_order_relaxed);
						g_actorColorG.store(-1.0f, std::memory_order_relaxed);
						g_actorColorB.store(-1.0f, std::memory_order_relaxed);
					}
					if (actorEnabled) g_actorResolveRequest.store(true, std::memory_order_relaxed);
					else g_actorRestoreRequest.store(true, std::memory_order_relaxed);
					Log("[LTM] preset actor lighting enabled=%d additive=%.2f strength=%.2f", actorEnabled ? 1 : 0, additive, strength);
				}
				if (const Json* gainJson = parsed.Get("gain"))
					presetGain = std::clamp(static_cast<float>(gainJson->Num(-1)), 0.1f, 200.0f);
				if (const Json* modeJson = parsed.Get("lightMode"))
					g_cleanLightMode.store(modeJson->Str() == "clean", std::memory_order_relaxed);
				if (const Json* beamsJson = parsed.Get("beams"))
					g_beamsAllowed.store(beamsJson->AsBool(false), std::memory_order_relaxed);
				if (const Json* bpmJson = parsed.Get("bpm"))
					g_beamBpm.store(ClampBeamParam(static_cast<float>(bpmJson->Num(128.0)), 40.0f, 260.0f, 128.0f), std::memory_order_relaxed);
				if (const Json* beatOffsetJson = parsed.Get("beatOffset"))
					g_beamBeatOffset.store(ClampBeamParam(static_cast<float>(beatOffsetJson->Num(0.0)), -120.0f, 120.0f, 0.0f), std::memory_order_relaxed);
				if (const Json* sceneJson = parsed.Get("disableSceneLights"))
					presetSceneOverride = sceneJson->AsBool(false) ? 1 : 0;
				if (const Json* distanceJson = parsed.Get("rigDistance"))
					g_rigDistance.store(std::clamp(static_cast<float>(distanceJson->Num(6.0)), 1.0f, 60.0f), std::memory_order_relaxed);
				if (const Json* rigJson = parsed.Get("rig"); rigJson && rigJson->kind == Json::Array)
				{
					for (const Json& item : rigJson->array)
					{
						if (item.kind != Json::Object) continue;
						CreateRequest request;
						if (const Json* value = item.Get("name")) request.name = value->Str();
						if (request.name.empty()) continue;
						Vec3 offset, rotation;
						ReadVector3(item.Get("offset"), offset);
						ReadVector3(item.Get("rotation"), rotation);
						request.relative = true;
						request.position = offset;
						request.rotation = EulerToQuat(rotation);
						if (const Json* value = item.Get("kind"))
						{
							request.kind = value->Str("spot");
							request.point = request.kind == "point";
						}
						if (const Json* value = item.Get("aim"); value && value->kind == Json::Array)
						{
							ReadVector3(value, request.aim);
							request.hasAim = true;
						}
						Vec3 color;
						if (ReadVector3(item.Get("color"), color)) request.color = Color{ color.x, color.y, color.z, 1.0f };
						if (const Json* value = item.Get("intensity")) request.intensity = static_cast<float>(value->Num(3));
						if (const Json* value = item.Get("range")) request.range = static_cast<float>(value->Num(16));
						if (const Json* value = item.Get("angle")) request.angle = static_cast<float>(value->Num(55));
						rig.push_back(request);
					}
				}
			}
			if (!parsedOk)
			{
				ok = false;
				errorCode = errorMessage.empty() ? "not_found" : "limit";
				if (errorMessage.empty()) errorMessage = "预设不存在或已损坏";
			}
			else if (sceneChanging)
			{
				ok = false; errorCode = "scene_changing"; errorMessage = "场景切换中，请稍后重新载入预设";
			}
			else
			{
				if (presetRig)
				{
					// 切换预设：不销毁旧灯（销毁会崩），按名称复用；多余的自建灯只关掉。
					g_createQueue.clear();
					g_deleteQueue.clear();
					g_disableQueue.clear(); // 旧的禁用请求不能误伤本次预设复用的灯
					const size_t queued = rig.size();
					std::set<std::string> keepNames;
					for (size_t index = 0; index < queued; ++index) keepNames.insert(rig[index].name);
					for (int id : g_createdIds)
					{
						bool keep = false;
						for (const LightInfo& light : g_lights)
							if (light.id == id) { keep = keepNames.count(light.name) != 0; break; }
						if (!keep) g_disableQueue.push_back(id);
					}
					for (size_t index = 0; index < queued; ++index)
						g_createQueue.push_back(std::move(rig[index]));
					Log("[LTM] preset rig queued=%zu oldCreated=%zu reuse=1", queued, g_createdIds.size());
				}
				if (presetGain > 0.0f) g_gain.store(presetGain, std::memory_order_relaxed);
				if (presetSceneOverride >= 0) g_sceneOverrideRequest.store(presetSceneOverride, std::memory_order_relaxed);
				const bool previousFollow = g_follow;
				for (Track& old : g_tracks) g_retiredTracks.push_back(std::move(old));
				g_tracks.clear();
				g_tracks = std::move(tracks);
				g_follow = follow;
				g_followFlag.store(follow, std::memory_order_relaxed);
				if (previousFollow && !follow) g_restorePose.store(true, std::memory_order_relaxed);
				++g_trackRevision;
				Log("[LTM] preset loaded tracks=%zu gain=%.1f (applied next tick)", g_tracks.size(),
					g_gain.load(std::memory_order_relaxed));
				result = "{\"ok\":true,\"follow\":";
				result += follow ? "true" : "false";
				result += ",\"trackRevision\":" + std::to_string(g_trackRevision) + '}';
			}
		}
		else if (method == "lighting.preset.delete")
		{
			const std::string name = params && params->Get("name") ? params->Get("name")->Str() : std::string();
			const std::wstring path = PresetPath(name);
			std::error_code error;
			if (path.empty() || !std::filesystem::remove(std::filesystem::path(path), error))
			{
				ok = false; errorCode = "not_found"; errorMessage = "预设不存在";
			}
			else result = "{\"ok\":true}";
		}
		else
		{
			ok = false;
			errorCode = "unknown_method";
			errorMessage = method;
		}

		std::string response = "{\"v\":1,\"type\":\"response\",\"id\":" + std::to_string(id) + ",\"ok\":";
		response += ok ? "true" : "false";
		response += ok ? ",\"result\":" : ",\"error\":{\"code\":\"" + JsonEscape(errorCode) + "\",\"message\":\"" + JsonEscape(errorMessage) + "\"}";
		if (ok) response += result;
		response += '}';
		if (requiredBytes) *requiredBytes = static_cast<uint32_t>(response.size() + 1);
		if (!responseJson || responseCapacity < response.size() + 1) return GAKU_E_SIZE;
		memcpy(responseJson, response.c_str(), response.size() + 1);
		return GAKU_OK;
	}

	// -------------------------------------------------------------- callbacks
	void RenderFrame(void* userData, int isNormalOuterFrame);

	void TryRegisterRenderFrame()
	{
		if (g_renderFrameActive.load(std::memory_order_relaxed)) return;
		if (!g_host || !g_host->queryService) return;
		const auto now = std::chrono::steady_clock::now();
		if (g_renderFrameAttempts > 0 && now - g_lastRenderAttempt < std::chrono::seconds(3)) return;
		if (g_renderFrameAttempts >= 8) return;
		g_lastRenderAttempt = now;
		++g_renderFrameAttempts;
		GakuRenderFrameService service{};
		if (g_host->queryService(g_host->hostContext, GAKU_SERVICE_RENDER_FRAME,
			GAKU_SERVICE_VERSION, sizeof(service), &service) != GAKU_OK || !service.registerObserver) return;
		static GakuRenderFrameBinding binding{};
		binding.abiVersion = GAKU_SERVICE_VERSION;
		binding.structSize = sizeof(GakuRenderFrameBinding);
		binding.name = "gakultm.lighting";
		binding.onBeforeRender = RenderFrame;
		if (service.registerObserver(service.context, &binding) == GAKU_OK)
		{
			g_renderFrameActive.store(true, std::memory_order_relaxed);
			Log("[LTM] render-frame observer registered");
			static GakuRenderFrameStatusService statusService{};
			if (g_host->queryService(g_host->hostContext, GAKU_SERVICE_RENDER_FRAME_STATUS,
				GAKU_SERVICE_VERSION, sizeof(statusService), &statusService) == GAKU_OK &&
				statusService.getStatus)
				g_renderFrameStatus = &statusService;
		}
	}

	bool RenderFrameHookActive()
	{
		if (!g_renderFrameActive.load(std::memory_order_relaxed)) return false;
		if (!g_renderFrameStatus || !g_renderFrameStatus->getStatus) return true;
		return g_renderFrameStatus->getStatus() == GAKU_RENDER_FRAME_HOOK_ACTIVE;
	}

	void RenderFrame(void*, int)
	{
		if (!g_api.ready) return;
		// The active scene can change between Tick and the render callback.
		// Leave cleanup and rebinding to Tick before touching cached objects.
		if (!g_hasActiveSceneHandle || ActiveSceneHandle() != g_lastActiveSceneHandle) return;
		g_renderFrameCount.fetch_add(1, std::memory_order_relaxed);
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			DropExpiredStageLeasesLocked();
			ApplyStaticsLocked();
			if (g_follow) ApplyPoseLocked(false); else if (!moonSaved.empty()) MoonUpdate(true);
		}
		MaintainActorLighting();
		ApplyActorLightingWrites();
		MaintainActorMulti();
		MainThreadBeamUpdate();
	}

	LONG CALLBACK CrashLogger(EXCEPTION_POINTERS* info)
	{
		static thread_local bool inside = false;
		if (inside || !info || !info->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
		inside = true;
		if (info->ExceptionRecord->ExceptionCode == 0xC0000005 && info->ContextRecord)
		{
			const CONTEXT* c = info->ContextRecord;
			Log("[LTM] CRASH AV addr=%p phase=%d marker=%p rip=%p rsp=%p rbx=%p r12=%p rdi=%p rsi=%p",
				info->ExceptionRecord->ExceptionAddress,
				g_scanPhase.load(std::memory_order_relaxed),
				g_scanMarker.load(std::memory_order_relaxed),
				reinterpret_cast<void*>(c->Rip), reinterpret_cast<void*>(c->Rsp),
				reinterpret_cast<void*>(c->Rbx), reinterpret_cast<void*>(c->R12),
				reinterpret_cast<void*>(c->Rdi), reinterpret_cast<void*>(c->Rsi));
		}
		inside = false;
		return EXCEPTION_CONTINUE_SEARCH;
	}

	GakuStatus Activate(const GakuHostApi* host, void** pluginState)
	{
		if (pluginState) *pluginState = nullptr;
		AddVectoredExceptionHandler(1, CrashLogger);
		g_host = host;
		{
			const std::wstring dir = ModuleDirectory();
			g_assetsDir = dir + L"GakuLTM.UI";
			g_dataDir = dir + L"GakuLTM";
		}
		{
			char safe[8]{};
			const DWORD length = GetEnvironmentVariableA("GAKULTM_SAFE_MODE", safe, sizeof(safe));
			g_safeMode = length > 0 && safe[0] == '1';
			if (g_safeMode) Log("[LTM] safe mode: actor lighting and markers disabled");
			{
				char mmd[8]{};
				const bool envFlag = GetEnvironmentVariableA("GAKULTM_MMD_EXPERIMENTAL", mmd, sizeof(mmd)) > 0 && mmd[0] == '1';
				std::error_code fileError;
				const bool fileFlag = std::filesystem::exists(std::filesystem::path(g_dataDir + L"\\mmd.experimental"), fileError);
				g_mmdExperimental = envFlag || fileFlag;
				Log("[LTM] mmd experimental=%d", g_mmdExperimental ? 1 : 0);
			}
		}
		g_presetDir = g_dataDir + L"\\presets";
		if (host && host->registerService)
		{
			static GakuWebPanelServiceV1 panel{ GAKU_WEB_PANEL_VERSION, sizeof(GakuWebPanelServiceV1), nullptr,
				WebGetAssets, WebOnShow, WebOnHide, WebOnTick, WebSetSink, WebHandleMessage, WebOnShutdown };
			host->registerService(host->hostContext, "gakultm.web-panel/v1", sizeof(panel), &panel);
		}
		TryRegisterRenderFrame();
		Log("[LTM] activated render-frame=%d", g_renderFrameActive.load() ? 1 : 0);
		return GAKU_OK;
	}

	void RuntimeReady(void*)
	{
		Log("[LTM] runtime ready");
		InitializeApi();
	}

	void ActorPoseCallback(void*, void* actor)
	{
		// 只在游戏回调里记指针，绝不在这里调 IL2CPP（避免在 LateUpdate 中途分配/GC）。
		g_actorPointer.store(actor, std::memory_order_relaxed);
		// 多人模式：同一个回调每个存活角色各触发一次，登记进定长 seen 表即可枚举角色。
		RegisterActorSeen(actor);
	}

	// 读取任意 actor 的身体中心/根 transform。
	// 只在角色层级里找 Renderer，不枚举场景对象（场景加载期间也不会踩到别的对象）。
	bool ResolveActorCenter(void* actor, Vec3& center, void*& rootTransform, bool& fromRenderer)
	{
		rootTransform = nullptr;
		fromRenderer = false;
		if (!actor || !g_api.methods.componentTransform) return false;
		if (!IsAlive(actor)) return false;
		void* root = InvokeEx(actor, g_api.methods.componentTransform, nullptr).value;
		if (!root) return false;
		rootTransform = root;

		const auto valid = [](const Vec3& value) {
			return fabsf(value.x) < 200.0f && value.y > -0.5f && value.y < 200.0f && fabsf(value.z) < 200.0f;
		};

		// 在演员层级里找 Renderer，取世界包围盒中心（角色身体位置）。
		std::vector<void*> queue{ root };
		for (size_t index = 0; index < queue.size() && index < 160; ++index)
		{
			void* transform = queue[index];
			if (!transform || !IsAlive(transform)) continue;
			if (g_api.methods.componentGo && g_api.methods.getComponent && g_api.rendererClass && g_api.methods.rendererGetBounds)
			{
				if (void* go = InvokeEx(transform, g_api.methods.componentGo, nullptr).value)
				{
					if (void* renderer = GetComponentDirect(go, g_api.rendererTypeObject))
					{
						Vec3 boundsCenter;
						if (ReadVec3(g_api.methods.rendererGetBounds, renderer, boundsCenter) && valid(boundsCenter))
						{
							center = boundsCenter;
							fromRenderer = true;
							if (g_api.methods.goGetLayer)
							{
								const Invocation layerResult = InvokeEx(go, g_api.methods.goGetLayer, nullptr);
								if (layerResult.ok && layerResult.value && g_api.unbox)
									g_actorLayer.store(*static_cast<const int*>(g_api.unbox(layerResult.value)), std::memory_order_relaxed);
							}
							return true;
						}
					}
				}
			}
			if (g_api.methods.transformGetChildCount && g_api.methods.transformGetChild)
			{
				int count = 0;
				if (ReadInt(g_api.methods.transformGetChildCount, transform, count))
				{
					for (int child = 0; child < count && child < 12; ++child)
					{
						void* childArgs[]{ &child };
						if (void* childTransform = InvokeEx(transform, g_api.methods.transformGetChild, childArgs).value)
							queue.push_back(childTransform);
					}
				}
			}
		}

		Vec3 position;
		if (!ReadVec3(g_api.methods.transformGetPosition, root, position) || !valid(position)) return false;
		center = Vec3{ position.x, position.y + 1.0f, position.z };
		return true;
	}

	// 通过加载器的 actor-entry 服务拿人物指针（CampusActorController::LateUpdate），
	// 不枚举场景对象，避免场景加载/切换时崩溃。
	bool ReadActorCenterOnce(Vec3& center)
	{
		void* actor = g_actorPointer.load(std::memory_order_relaxed);
		if (!actor) return false;
		void* root = nullptr;
		bool fromRenderer = false;
		if (!ResolveActorCenter(actor, center, root, fromRenderer))
		{
			if (actor && !IsAlive(actor)) g_actorPointer.store(nullptr, std::memory_order_relaxed);
			return false;
		}
		g_actorX.store(center.x, std::memory_order_relaxed);
		g_actorY.store(center.y, std::memory_order_relaxed);
		g_actorZ.store(center.z, std::memory_order_relaxed);
		g_actorPoseStamp.store(GetTickCount64(), std::memory_order_relaxed);
		if (fromRenderer)
			Log("[LTM] actor center from renderer bounds %.2f,%.2f,%.2f", center.x, center.y, center.z);
		else
			Log("[LTM] actor center from root transform %.2f,%.2f,%.2f", center.x, center.y, center.z);
		return true;
	}

	void EnsureActorEntry()
	{
		if (g_actorEntryRegistered || !g_host || !g_host->queryService) return;
		static ULONGLONG lastAttempt = 0;
		if (GetTickCount64() - lastAttempt < 1000) return;
		lastAttempt = GetTickCount64();
		GakuActorEntryService service{};
		if (g_host->queryService(g_host->hostContext, GAKU_SERVICE_ACTOR_ENTRY,
			GAKU_ABI_VERSION, sizeof(service), &service) != GAKU_OK || !service.registerEntry) return;
		GakuActorEntryBinding binding{};
		binding.abiVersion = GAKU_ABI_VERSION;
		binding.structSize = sizeof(binding);
		binding.phase = GAKU_ACTOR_ENTRY_AFTER;
		binding.name = "gakultm.actor-pose";
		binding.callback = &ActorPoseCallback;
		if (service.registerEntry(service.context, &binding) == GAKU_OK)
		{
			g_actorEntryService = service;
			g_actorEntryRegistered = true;
			Log("[LTM] actor-entry observer registered");
		}
	}

	bool IsCreatedLight(int id) { return g_createdIds.find(id) != g_createdIds.end(); }

	// 关闭/恢复场景自带的灯（只改 enabled，不动动画数据）。
	int SetSceneLightsEnabledLocked(bool enabled, bool trackedOnly)
	{
		int changed = 0;
		for (LightInfo& light : g_lights)
		{
			if (!light.component || !light.transform || IsCreatedLight(light.id)) continue;
			// 方向光通常是游戏的主光（URP 主光），关掉会让部分后处理/渲染空指针崩溃。
			if (light.type == 1 || ProtectedStageLightLocked(light)) continue;
			// Restore and enforce only lights disabled by this override.
			if ((enabled || trackedOnly) && !g_sceneDimmed.count(light.id)) continue;
			if (!IsAlive(light.component)) continue;
			if (!enabled)
			{
				bool liveEnabled = light.enabled;
				if (!TryReadBool(g_api.methods.behaviourGetEnabled, light.component, liveEnabled) && trackedOnly) continue;
				light.enabled = liveEnabled;
				if (!liveEnabled) continue;
			}
			bool value = enabled;
			void* args[]{ &value };
			if (InvokeOk(light.component, g_api.methods.behaviourSetEnabled, args))
			{
				light.enabled = enabled;
				if (enabled) g_sceneDimmed.erase(light.id);
				else g_sceneDimmed.insert(light.id);
				++changed;
			}
		}
		return changed;
	}

	// 游戏演出可能每帧重开灯；低频补一次，避免被打回。
	void EnforceSceneOverride()
	{
		if (!g_sceneOverride.load(std::memory_order_relaxed)) return;
		static ULONGLONG last = 0;
		const auto now = GetTickCount64();
		if (now - last < 1500) return;
		last = now;
		std::lock_guard<std::mutex> lock(g_mutex);
		if (!g_sceneDimmed.empty() && g_sceneOverride.load(std::memory_order_relaxed))
			SetSceneLightsEnabledLocked(false, true);
	}

	// 环境光（烘焙 GI 的补充亮度）：压低后实时灯更突出。
	void ApplyAmbientDimLocked(bool enabled)
	{
		if (!g_api.ambientGetIntensity || !g_api.ambientSetIntensity) return;
		float current = 1.0f;
		void* getArgs[]{ &current };
		if (!InvokeOk(nullptr, g_api.ambientGetIntensity, getArgs)) return;
		if (enabled)
		{
			if (g_savedAmbient < 0.0f) g_savedAmbient = current;
			float value = g_ambientLevel.load(std::memory_order_relaxed);
			void* args[]{ &value };
			InvokeOk(nullptr, g_api.ambientSetIntensity, args);
		}
		else if (g_savedAmbient >= 0.0f)
		{
			float value = g_savedAmbient;
			void* args[]{ &value };
			InvokeOk(nullptr, g_api.ambientSetIntensity, args);
			g_savedAmbient = -1.0f;
		}
	}

	void RecenerRigLocked(float distance, int mode)
	{
		const char* modeName = mode == 1 ? "camera" : (mode == 2 ? "actor" : "auto");
		const Vec3 center = RigCenter(distance, modeName);
		g_rigCenter = center;
		size_t moved = 0;
		for (const auto& entry : g_rigOffsets)
		{
			if (g_createdIds.find(entry.first) == g_createdIds.end()) continue;
			for (LightInfo& light : g_lights)
			{
				if (light.id != entry.first || !light.transform) continue;
				if (!IsAlive(light.component) || !IsAlive(light.transform)) break;
				const Vec3 target{ center.x + entry.second.x, center.y + entry.second.y, center.z + entry.second.z };
				float values[3]{ target.x, target.y, target.z };
				void* args[]{ values };
				InvokeOk(light.transform, g_api.methods.transformSetPosition, args);
				light.position = target;
				g_appliedPose.erase(light.id);
				++moved;
				break;
			}
		}
		Log("[LTM] rig recentered distance=%.1f moved=%zu", distance, moved);
	}

	// ---------------------------------------------------- GakuAutoTools registry
	GakuStatus WebHandleMessage(void*, const char*, uint32_t, char*, uint32_t*);

	GakuStatus ToolWriteJson(const std::string& body, uint32_t capacity, char* out, uint32_t* required)
	{
		if (!required) return GAKU_E_INVALID_ARGUMENT;
		*required = static_cast<uint32_t>(body.size()) + 1;
		if (!out || capacity < *required) return GAKU_E_SIZE;
		std::memcpy(out, body.c_str(), *required);
		return GAKU_OK;
	}

	GakuStatus ToolStageLightingState(void*, const char*, uint32_t capacity, char* out, uint32_t* required)
	{
		GakuStageLightingStateV1 service{};
		if (!g_host || !g_host->queryService ||
			g_host->queryService(g_host->hostContext, GAKU_STAGE_LIGHTING_STATE_SERVICE,
				GAKU_STAGE_LIGHTING_STATE_VERSION, sizeof(service), &service) != GAKU_OK ||
			service.abiVersion != GAKU_STAGE_LIGHTING_STATE_VERSION || service.structSize != sizeof(service) || !service.getSnapshot)
			return ToolWriteJson(R"({"ok":true,"available":false,"reason":"service_unavailable"})", capacity, out, required);
		GakuStageLightingSnapshotV1 stage{};
		if (service.getSnapshot(sizeof(stage), &stage) != GAKU_OK ||
			stage.abiVersion != GAKU_STAGE_LIGHTING_STATE_VERSION || stage.structSize != sizeof(stage) || !stage.timelineScene)
			return ToolWriteJson(R"({"ok":true,"available":false,"reason":"stage_not_ready"})", capacity, out, required);
		std::string body = R"({"ok":true,"available":true,"environmentScene":)" + std::to_string(stage.environmentScene) +
			R"(,"timelineScene":)" + std::to_string(stage.timelineScene) +
			R"(,"requestedLightingTracks":)" + std::to_string(stage.requestedLightingTracks) +
			R"(,"availableLightingTracks":)" + std::to_string(stage.availableLightingTracks) +
			R"(,"availableLightingGroups":)" + std::to_string(stage.availableLightingGroups) +
			R"(,"requestedLightingGroups":)" + std::to_string(stage.requestedLightingGroups);
		if (g_api.ready && g_api.unbox && g_api.methods.sceneGetHandle && g_api.methods.gameObjectGetScene)
		{
			body += R"(,"lights":[)";
			bool first = true;
			for (const auto& light : ScanLights())
			{
				void* go = GetGameObject(light.component);
				if (!go) continue;
				const auto scene = InvokeEx(go, g_api.methods.gameObjectGetScene, nullptr);
				void* value = scene.ok && scene.value ? g_api.unbox(scene.value) : nullptr;
				int handle = 0;
				if (!value || !ReadInt(g_api.methods.sceneGetHandle, value, handle) ||
					!handle || (handle != stage.timelineScene && handle != stage.environmentScene)) continue;
				if (!first) body += ',';
				first = false;
				body += R"({"id":)" + std::to_string(light.id) + R"(,"scene":)" + std::to_string(handle) +
					R"(,"path":")" + JsonEscape(light.path) + R"(","type":)" + std::to_string(light.type) + '}';
			}
			body += ']';
		}
		return ToolWriteJson(body + '}', capacity, out, required);
	}

	// 场景句柄让 LTM 区分“活动场景的灯”和 GakuStage 挂载的原生舞台灯，
	// 后者不在活动场景里，但仍是已加载对象，FindObjectsOfType 能看到。
	// 接管一盏舞台灯：先存原值，再让既有时间轴驱动它；同对象上的原生光束
	// 一并纳入。返回是否绑定到光束，便于脚本判断配对结果。
	GakuStatus ToolStageTakeover(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		int id = 0;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
			if (const Json* value = parsed.Get("id")) id = static_cast<int>(value->Num(0));
		if (id == 0) return ToolWriteJson(R"({"ok":false,"error":"id required"})", capacity, out, required);
		std::lock_guard<std::mutex> lock(g_mutex);
		const LightInfo* info = FindLightLocked(id);
		if (!info) return ToolWriteJson(R"({"ok":false,"error":"light_missing"})", capacity, out, required);
		if (!g_api.ready) return ToolWriteJson(R"({"ok":false,"error":"api_unavailable"})", capacity, out, required);
		if (g_stageBeams.count(id))
			return ToolWriteJson(g_stageBeams.at(id).beam ? R"({"ok":true,"already":true,"beam":true})" :
				R"({"ok":true,"already":true,"beam":false})", capacity, out, required);
		for (const Track& track : g_tracks)
			if (track.id == id) return ToolWriteJson(R"({"ok":false,"error":"light_already_tracked"})", capacity, out, required);
		if (g_tracks.size() >= 256) return ToolWriteJson(R"({"ok":false,"error":"track_limit"})", capacity, out, required);
		GakuStageLightingLeaseV1 service{};
		if (trackRequest || (g_stagePanel.stock && !IsStageFixtureLocked(id)) || !StageLightingLeaseService(service))
			return ToolWriteJson(R"({"ok":false,"error":"stage_service_unavailable"})", capacity, out, required);
		if (g_snapshots.count(id))
			return ToolWriteJson(R"({"ok":false,"error":"light_already_modified"})", capacity, out, required);
		if (!SnapshotLocked(id, *info))
			return ToolWriteJson(R"({"ok":false,"error":"snapshot_failed"})", capacity, out, required);
		if (!AttachStageBeamLocked(id, info->component))
		{
			g_snapshots.erase(id);
			return ToolWriteJson(R"({"ok":false,"error":"native_beam_or_lease_unavailable"})", capacity, out, required);
		}
		Track track;
		track.id = info->id;
		track.stageOwned = true;
		track.name = info->name;
		track.path = info->path;
		track.color = info->color;
		track.intensity = info->intensity;
		track.range = info->range;
		track.angle = info->angle;
		track.enabled = info->enabled;
		track.resolved = true;
		track.component = info->component;
		track.transform = info->transform;
		g_tracks.push_back(std::move(track));
		++g_trackRevision;
		return ToolWriteJson(R"({"ok":true,"id":)" + std::to_string(id) +
			R"(,"beam":)" + (g_stageBeams.at(id).beam ? "true}" : "false}"), capacity, out, required);
	}

	// 解除接管：恢复原值并移出灯组；重复解除保持幂等。
	GakuStatus ToolStageRelease(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		int id = 0;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
			if (const Json* value = parsed.Get("id")) id = static_cast<int>(value->Num(0));
		if (id == 0) return ToolWriteJson(R"({"ok":false,"error":"id required"})", capacity, out, required);
		std::lock_guard<std::mutex> lock(g_mutex);
		if (!g_stageBeams.count(id))
			return ToolWriteJson(R"({"ok":true,"removed":false,"restored":false,"beamRestored":false})", capacity, out, required);
		bool removed = false;
		for (size_t index = 0; index < g_tracks.size(); ++index)
		{
			if (g_tracks[index].id != id) continue;
			g_retiredTracks.push_back(std::move(g_tracks[index]));
			g_tracks.erase(g_tracks.begin() + static_cast<std::ptrdiff_t>(index));
			removed = true;
			break;
		}
		bool restored = false;
		const auto snapshot = g_snapshots.find(id);
		const LightInfo* info = FindLightLocked(id);
		if (StageLeaseCurrent(g_stageBeams.at(id)) && snapshot != g_snapshots.end() && snapshot->second.valid && info && info->component &&
			IsAlive(info->component) && info->transform && IsAlive(info->transform) && g_api.ready)
		{
			restored = RestoreLightSnapshot(*info, snapshot->second);
		}
		if (snapshot != g_snapshots.end()) g_snapshots.erase(snapshot);
		g_appliedStatic.erase(id);
		g_appliedPose.erase(id);
		const bool beamRestored = DetachStageBeamLocked(id);
		if (removed) ++g_trackRevision;
		return ToolWriteJson(R"({"ok":true,"removed":)" + std::string(removed ? "true" : "false") +
			R"(,"restored":)" + (restored ? "true" : "false") +
			R"(,"beamRestored":)" + (beamRestored ? "true" : "false") + '}', capacity, out, required);
	}

	#include "Stage2Fixtures.inl"
    StagePanelState ReadStagePanel()
    {
        StagePanelState panel;
        Json response;
        if (!StageRequest(R"({"v":1,"id":0,"type":"request","method":"stage.status","params":{}})",response)) return panel;
        const Json* mount = response.Get("result");
		if (!mount) return panel;
		if (const auto* id = mount->Get("activeStageId")) panel.stage = id->Str();
		const auto* status = mount->Get("mountStatus");
		if (!status) return panel;
		if (status->Num() == 2) { panel.status = "loading"; return panel; }
		if (status->Num() == -1) { panel.status = "failed"; return panel; }
		if (status->Num() != 1) return panel;
		const auto* version=mount->Get("pluginVersion");
        if (version && version->Str().starts_with("2.")) {
            ReadStockPanel(*mount,panel);
            return panel;
        }
        GakuStageLightingLeaseV1 lease{};
        GakuStageLightingStateV1 service{};
		if (!StageLightingLeaseService(lease) ||
			g_host->queryService(g_host->hostContext, GAKU_STAGE_LIGHTING_STATE_SERVICE,
				GAKU_STAGE_LIGHTING_STATE_VERSION, sizeof(service), &service) != GAKU_OK || !service.getSnapshot)
		{
			panel.status = "service_unavailable";
			return panel;
		}
		GakuStageLightingSnapshotV1 snapshot{};
		if (service.getSnapshot(sizeof(snapshot), &snapshot) != GAKU_OK || !snapshot.timelineScene)
		{
			panel.status = "timeline_unavailable";
			return panel;
		}
		panel.scene = snapshot.timelineScene;
		panel.status = "scanning";
		return panel;
	}

	void UpdateStagePanel(bool force = false)
	{
		static auto nextPoll = std::chrono::steady_clock::time_point{};
		const auto now = std::chrono::steady_clock::now();
		std::optional<StagePanelCommand> command;
        std::optional<StageTrackRequest> change;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			if (!force && !useStageClock.load() && !trackRequest && !g_panelVisible.load(std::memory_order_relaxed) && !g_stagePanelCommand && g_stageBeams.empty()) return;
			if (!force && now < nextPoll && !g_stagePanelCommand && !trackRequest) return;
            change=trackRequest;
			command = g_stagePanelCommand;
		}
		nextPoll = now + std::chrono::milliseconds(useStageClock.load() || localStage.scene ? 350 : 850);
        stagePlaying=false;
        auto panel = ReadStagePanel();
        if(change) {
            unsigned previous=0;
            bool valid=false;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                previous=changedTracks;
                valid=panel.stock && change->stage==panel.stage && stageLoaded() &&
                    g_stageBeams.empty() && (change->restore ||
                    (!panel.flags.suppressed() && g_stagePanel.scene && g_stagePanel.stage==panel.stage));
            }
            const unsigned mask=change->restore ? previous : panel.flags.conflicts();
            const unsigned applied=valid ? SwitchTracks(panel.stage,mask,change->restore) : 0;
            panel=ReadStagePanel();
            valid=valid && panel.stock && panel.stage==change->stage && applied==mask &&
                (change->restore ? (panel.flags.enabled & mask)==mask : !panel.flags.conflicts());
            std::lock_guard<std::mutex> guard(g_mutex);
            if(change->restore) changedTracks&=~applied;
            else if(applied) {changedTracks|=applied;changedMount=change->stage;}
            stageNotice=valid ? (change->restore?"已恢复本次关闭的灯轨":"原生灯轨已暂停") : "切换未完成，请核对 Stage 灯轨";
            trackRequest.reset();
        }
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if(panel.stock) {
                PopulateStockLocked(panel);
                if(!change && panel.flags.conflicts() && changedTracks) {
                    changedTracks &= ~panel.flags.enabled;
                    stageNotice.clear();
                }
            }
            const int newScene=panel.stock && std::string_view(panel.status)=="ready" ? panel.scene : 0;
            if(localStage.scene && localStage.scene!=newScene) {
                localStage.invalidate();
                moonSaved.clear();aimValid=false;
                DropExpiredStageLeasesLocked();
                for(auto& f:panel.fixtures) f.leased=false;
                if(panel.stock) g_scanRequested.store(true,std::memory_order_relaxed);
            }
            localStage.scene=newScene;
            if (panel.scene && !panel.stock)
            {
                GakuStageLightingFixturesV1 discovery{};
				const bool canDiscover = g_host->queryService(g_host->hostContext, GAKU_STAGE_LIGHTING_FIXTURES_SERVICE,
					1, sizeof(discovery), &discovery) == GAKU_OK && discovery.enumerate;
				if (canDiscover)
				{
					uint32_t count = 0;
					const auto status = discovery.enumerate(panel.scene, 0, nullptr, &count);
					if ((status == GAKU_OK || status == GAKU_E_SIZE) && count && count <= 1024)
					{
						std::vector<GakuStageLightingFixtureV1> entries(count);
						if (discovery.enumerate(panel.scene, count, entries.data(), &count) == GAKU_OK)
						{
							entries.resize(count);
							std::unordered_set<int> missing;
							for (const auto& entry : entries)
								if (!FindLightLocked(entry.light)) missing.insert(entry.light);
							// Never enumerate Unity lights from the discovery poll: it runs while the
							// mounted scene may still be settling. Ask Tick for one delayed rescan.
							if (!missing.empty() && !g_pendingAutoRescan)
							{
								g_pendingAutoRescan = true;
								g_autoRescanAt = now + std::chrono::seconds(2);
							}
							for (const auto& entry : entries)
								if (const auto* light = FindLightLocked(entry.light))
									panel.fixtures.push_back({light->id, light->name, light->path, entry.beam != 0, HasStageBeamLocked(light->id), light->position, light->euler});
						}
					}
				}
				else if (panel.stage == kStageFixtureStage)
				{
					for (const auto& light : g_lights)
						if (light.path == kStageFixturePath && light.type == 0 && IsAlive(light.component) &&
							GetObjectScene(GetGameObject(light.component)) == panel.scene)
							panel.fixtures.push_back({light.id, light.name, light.path, true, HasStageBeamLocked(light.id), light.position, light.euler});
					if (panel.fixtures.empty() && panel.scene != g_stagePanel.scene) g_scanRequested.store(true, std::memory_order_relaxed);
				}
				panel.status = !panel.fixtures.empty() ? "ready" : !canDiscover && panel.stage == kStageFixtureStage ? "scanning" : "unsupported";
			}
			g_stagePanel = panel;
		}
		if (!command) return;

		std::string error;
		if (std::string_view(panel.status)!="ready" || command->scene != panel.scene || std::none_of(panel.fixtures.begin(), panel.fixtures.end(),
			[&](const auto& fixture) { return fixture.id == command->light; }))
			error = "舞台或灯具已切换，请重新选择。";
		else
		{
			char reply[512]{};
			uint32_t required = 0;
			const auto args = R"({"id":)" + std::to_string(command->light) + '}';
			const auto tool = command->release ? ToolStageRelease : ToolStageTakeover;
			Json result;
			if (tool(nullptr, args.c_str(), sizeof(reply), reply, &required) != GAKU_OK ||
				!ParseJson(reply, result) || !result.Get("ok") || !result.Get("ok")->AsBool(false))
				error = command->release ? "释放失败，请检查当前舞台。" : "接管失败。请确认原生轨道就绪，并移除已加入的同一盏灯。";
			else if (command->release && (!result.Get("restored") || !result.Get("restored")->AsBool(false) ||
				!result.Get("beamRestored") || !result.Get("beamRestored")->AsBool(false)))
				error = "灯具已退出灯组，原值未能完整恢复。";
			else if (!command->release)
			{
				std::lock_guard<std::mutex> lock(g_mutex);
				const auto track = std::find_if(g_tracks.begin(), g_tracks.end(), [&](const Track& item) { return item.id == command->light; });
				if (track != g_tracks.end() && track->keys.empty())
				{
					Key key{};
					key.time = std::max(0.0, g_transport.time);
					key.enabled = track->enabled;
					key.color = track->color;
					key.intensity = track->intensity;
					key.position = ScanVec3(g_api.methods.transformGetPosition, track->transform);
					key.rotation = ScanVec3(g_api.methods.transformGetEuler, track->transform);
					track->keys.push_back(key);
				}
				g_follow = true;
				g_followFlag.store(true, std::memory_order_relaxed);
				g_previewValid = false;
			}
		}
		std::lock_guard<std::mutex> lock(g_mutex);
		for (auto& fixture : g_stagePanel.fixtures) fixture.leased = HasStageBeamLocked(fixture.id);
		g_stagePanelCommandError = std::move(error);
		++g_stagePanelCommandRevision;
		g_stagePanelCommand.reset();
	}

	GakuStatus ToolStageFixtures(void*, const char*, uint32_t capacity, char* out, uint32_t* required)
	{
		UpdateStagePanel(true);
		return WebHandleMessage(nullptr, R"({"v":1,"id":0,"method":"lighting.stage.state"})", capacity, out, required);
	}

	GakuStatus ToolLightsState(void*, const char*, uint32_t capacity, char* out, uint32_t* required)
	{
		if (!g_api.ready) return ToolWriteJson(R"({"ok":true,"available":false,"reason":"api_not_ready"})", capacity, out, required);
		const int active = g_hasActiveSceneHandle ? ActiveSceneHandle() : 0;
		std::string body = R"({"ok":true,"available":true,"activeScene":)" + std::to_string(active) + R"(,"lights":[)";
		bool first = true;
		for (const LightInfo& light : ScanLights())
		{
			int scene = 0;
			if (void* go = GetGameObject(light.component))
			{
				if (g_api.unbox && g_api.methods.gameObjectGetScene && g_api.methods.sceneGetHandle)
				{
					const Invocation boxed = InvokeEx(go, g_api.methods.gameObjectGetScene, nullptr);
					void* value = boxed.ok && boxed.value ? g_api.unbox(boxed.value) : nullptr;
					if (!value || !ReadInt(g_api.methods.sceneGetHandle, value, scene)) scene = 0;
				}
			}
			if (!first) body += ',';
			first = false;
			body += R"({"id":)" + std::to_string(light.id) +
				R"(,"scene":)" + std::to_string(scene) +
				R"(,"name":")" + JsonEscape(light.name) +
				R"(","path":")" + JsonEscape(light.path) +
				R"(","type":)" + std::to_string(light.type) +
				R"(,"enabled":)" + (light.enabled ? "true" : "false") +
				R"(,"intensity":)" + JsonNumber(light.intensity, 4) +
				R"(,"range":)" + JsonNumber(light.range, 4) + R"(,"angle":)" + JsonNumber(light.angle, 4) +
				R"(,"rot":[)" + JsonNumber(light.euler.x, 4) + ',' + JsonNumber(light.euler.y, 4) + ',' + JsonNumber(light.euler.z, 4) + ']' +
				R"(,"pos":[)" + JsonNumber(light.position.x, 4) + ',' + JsonNumber(light.position.y, 4) + ',' + JsonNumber(light.position.z, 4) + ']' +
				R"(,"color":[)" + JsonNumber(light.color.r, 4) + ',' + JsonNumber(light.color.g, 4) + ',' + JsonNumber(light.color.b, 4) + "]}";
		}
		body += ']';
		body += R"(,"beams":[)";
		bool firstBeam = true;
		std::vector<void*> listed = FindBeams(false);
		if (listed.empty()) listed = FindBeams(true);
		for (void* beam : listed)
		{
			if (!IsAlive(beam)) continue;
			const int id = GetInstanceId(beam);
			if (!id) continue;
			int scene = 0;
			if (void* go = GetGameObject(beam))
			{
				if (g_api.unbox && g_api.methods.gameObjectGetScene && g_api.methods.sceneGetHandle)
				{
					const Invocation boxed = InvokeEx(go, g_api.methods.gameObjectGetScene, nullptr);
					void* value = boxed.ok && boxed.value ? g_api.unbox(boxed.value) : nullptr;
					if (!value || !ReadInt(g_api.methods.sceneGetHandle, value, scene)) scene = 0;
				}
			}
			if (!firstBeam) body += ',';
			firstBeam = false;
			body += R"({"id":)" + std::to_string(id) +
				R"(,"scene":)" + std::to_string(scene) +
				R"(,"name":")" + JsonEscape(GetName(beam)) +
				R"(","path":")" + JsonEscape(BuildPath(g_api.methods.componentTransform ? InvokeEx(beam, g_api.methods.componentTransform, nullptr).value : nullptr)) + '"';
			bool enabled = false;
			if (TryReadBool(g_api.methods.behaviourGetEnabled, beam, enabled))
				body += enabled ? R"(,"enabled":true)" : R"(,"enabled":false)";
			if (g_api.objectClassOf && g_api.findField && g_api.fieldGetValue)
			{
				if (void* klass = g_api.objectClassOf(beam))
				{
					for (const char* name : {"intensityInside", "intensityOutside"})
					{
						if (void* field = g_api.findField(klass, name))
						{
							float value = NAN;
							g_api.fieldGetValue(beam, field, &value);
							if (std::isfinite(value)) body += std::string(",\"") + name + "\":" + JsonNumber(value, 4);
						}
					}
					if (void* field = g_api.findField(klass, "color"))
					{
						float rgba[4]{ NAN, NAN, NAN, NAN };
						g_api.fieldGetValue(beam, field, rgba);
						if (std::isfinite(rgba[0]) && std::isfinite(rgba[1]) && std::isfinite(rgba[2]))
							body += R"(,"color":[)" + JsonNumber(rgba[0], 4) + ',' + JsonNumber(rgba[1], 4) + ',' + JsonNumber(rgba[2], 4) + ']';
					}
				}
			}
			body += '}';
		}
		body += "]}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolTracksState(void*, const char*, uint32_t capacity, char* out, uint32_t* required)
	{
		std::string body;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			body = TracksToJsonLocked();
		}
		// Keep the same {"ok":true,…} envelope as the other tools.
		if (!body.empty() && body.front() == '{') body.insert(1, "\"ok\":true,");
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolState(void*, const char*, uint32_t capacity, char* out, uint32_t* required)
	{
		std::string body = "{\"ok\":true,\"plugin\":\"gakultm\"";
		body += ",\"version\":\""; body += kLtmVersion; body += "\"";
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			body += ",\"lights\":" + std::to_string(g_lights.size());
			body += ",\"tracks\":" + std::to_string(g_tracks.size());
			body += ",\"created\":" + std::to_string(g_createdIds.size());
			body += ",\"follow\":";
			body += g_followFlag.load(std::memory_order_relaxed) ? "true" : "false";
			body += ",\"motion\":{\"connected\":";
			body += (g_transport.available || g_motionReady.load(std::memory_order_relaxed)) ? "true" : "false";
			body += ",\"source\":\"";
			body += g_transport.available ? (g_transport.nativeClock ? "native" : "web-panel") : "unavailable";
			body += "\",\"available\":";
			body += g_transport.available ? "true" : "false";
			body += ",\"state\":\"" + JsonEscape(g_transport.state) + "\"";
			body += ",\"time\":" + JsonNumber(g_transport.time, 4);
			body += ",\"appliedTime\":" + JsonNumber(CurrentApplyTimeLocked(), 17);
			body += ",\"duration\":" + JsonNumber(g_transport.duration, 4) + "}";
		}
		body += ",\"gain\":" + JsonNumber(g_gain.load(std::memory_order_relaxed));
		body += ",\"sceneOverride\":";
		body += g_sceneOverride.load(std::memory_order_relaxed) ? "true" : "false";
		body += ",\"ambientDim\":";
		body += g_ambientDim.load(std::memory_order_relaxed) ? "true" : "false";
		body += ",\"beams\":";
		body += g_beamsAllowed.load(std::memory_order_relaxed) ? "true" : "false";
		body += ",\"cleanLightMode\":";
		body += g_cleanLightMode.load(std::memory_order_relaxed) ? "true" : "false";
		body += ",\"beamWidth\":" + JsonNumber(g_beamWidthScale.load(std::memory_order_relaxed), 3);
		body += ",\"beamAlpha\":" + JsonNumber(g_beamAlphaScale.load(std::memory_order_relaxed), 3);
		body += ",\"beamBpm\":" + JsonNumber(g_beamBpm.load(std::memory_order_relaxed), 5);
		body += ",\"beamBeatOffset\":" + JsonNumber(g_beamBeatOffset.load(std::memory_order_relaxed), 3);
		{
			std::lock_guard<std::mutex> infoLock(g_actorInfoMutex);
			body += ",\"actorFill\":{\"requested\":";
			body += g_actorEnabledRequest.load(std::memory_order_relaxed) ? "true" : "false";
			body += ",\"volumeReady\":";
			body += g_actorInfoFound ? "true" : "false";
			body += ",\"additive\":" + JsonNumber(g_actorAdditiveRequest.load(std::memory_order_relaxed), 3);
			body += ",\"adaptive\":" + JsonNumber(g_actorAdaptiveFactor.load(std::memory_order_relaxed), 3);
			body += ",\"nativeDiscoveryEnabled\":";
			body += kNativeActorDiscoveryEnabled ? "true" : "false";
			body += ",\"nativeParams\":" + std::to_string(g_actorNativeCount.load(std::memory_order_relaxed)) + "}";
		}
		body += ",\"actorMulti\":";
		body += g_actorMultiEnabled.load(std::memory_order_relaxed) ? "true" : "false";
		body += ",\"actorCount\":" + std::to_string(g_actorCount.load(std::memory_order_relaxed));
		body += ",\"riggedActors\":" + std::to_string(g_actorRiggedCount.load(std::memory_order_relaxed));
		body += ",\"mmdMaterials\":";
		body += g_mmdMaterialsOn.load(std::memory_order_relaxed) ? "true" : "false";
		{
			std::lock_guard<std::mutex> multiLock(g_actorMultiMutex);
			body += ",\"multiStatus\":\"" + JsonEscape(g_actorMultiStatus) + "\"";
			body += ",\"actorIds\":[";
			for (size_t index = 0; index < g_actorIdSnapshot.size(); ++index)
			{
				if (index) body += ',';
				body += std::to_string(g_actorIdSnapshot[index]);
			}
			body += "]";
		}
		body += "}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolCreatedLightState(void*, const char*, uint32_t capacity, char* out, uint32_t* required)
	{
		const int scene = g_api.ready && g_hasActiveSceneHandle && !ActorSuspendedBySceneChange()
			? ActiveSceneHandle() : 0;
		if (scene == 0 || scene != g_lastActiveSceneHandle)
			return ToolWriteJson("{\"ok\":true,\"available\":false,\"lights\":[]}", capacity, out, required);

		std::lock_guard<std::mutex> lock(g_mutex);
		std::string body = "{\"ok\":true,\"available\":true,\"sampleTime\":" +
			JsonNumber(CurrentApplyTimeLocked(), 17) + ",\"lights\":[";
		bool first = true;
		for (const LightInfo& light : g_lights)
		{
			if (!g_createdIds.count(light.id) || !light.component || !IsAlive(light.component)) continue;
			bool enabled = false;
			float intensity = 0.0f;
			const bool enabledRead = TryReadBool(g_api.methods.behaviourGetEnabled, light.component, enabled);
			const bool intensityRead = ReadFloat(g_api.methods.lightGetIntensity, light.component, intensity);
			if (!first) body += ',';
			first = false;
			body += "{\"id\":" + std::to_string(light.id) + ",\"name\":\"" + JsonEscape(light.name) +
				"\",\"enabled\":" + (enabledRead ? (enabled ? "true" : "false") : "null") +
				",\"intensity\":" + (intensityRead ? JsonNumber(intensity, 6) : "null") + "}";
		}
		body += "]}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolActorRigState(void*, const char*, uint32_t capacity, char* out, uint32_t* required)
	{
		const int scene = g_api.ready && g_hasActiveSceneHandle && !ActorSuspendedBySceneChange()
			? ActiveSceneHandle() : 0;
		if (scene == 0 || scene != g_lastActiveSceneHandle)
			return ToolWriteJson("{\"ok\":true,\"available\":false,\"actors\":[]}", capacity, out, required);

		const auto positionJson = [](const Vec3& position) {
			return "[" + JsonNumber(position.x, 5) + "," + JsonNumber(position.y, 5) + "," + JsonNumber(position.z, 5) + "]";
		};
		std::lock_guard<std::mutex> lock(g_mutex);
		std::unordered_map<std::string, std::string> names;
		{
			std::lock_guard<std::mutex> settingsLock(g_actorMultiMutex);
			names = g_actorNameByCode;
		}
		std::string body = "{\"ok\":true,\"available\":true,\"poseUpdates\":{\"written\":" +
			std::to_string(g_actorRigPoseStats.written) + ",\"skipped\":" + std::to_string(g_actorRigPoseStats.skipped) +
			",\"failed\":" + std::to_string(g_actorRigPoseStats.failed) + "},\"actors\":[";
		bool firstActor = true;
		for (const ActorTrack& actor : g_actors)
		{
			if (!firstActor) body += ',';
			firstActor = false;
			body += "{\"id\":" + std::to_string(actor.id) + ",\"root\":";
			body += actor.hasRootPosition ? positionJson(actor.rootPosition) : "null";
			body += ",\"boundsCenter\":";
			body += actor.lastBoundsTick != 0 ? positionJson(actor.boundsCenter) : "null";
			const auto name = names.find(actor.character);
			body += ",\"character\":\"" + JsonEscape(actor.character) + "\"";
			body += ",\"name\":\"" + JsonEscape(name == names.end() ? std::string() : name->second) + "\"";
			body += ",\"instanceId\":" + std::to_string(actor.rootGoId);
			body += ",\"componentId\":" + std::to_string(actor.componentId);
			body += R"(,"lights":[)";
			bool firstLight = true;
			for (int role = 0; role < kActorRigLightsPerActor; ++role)
			{
				std::string name;
				LightInfo light;
				if (!BuildActorRigLightName(actor.id, role, name) || !FindActorRigLightLocked(name, light) ||
					!light.component || !light.transform || !IsAlive(light.component) || !IsAlive(light.transform)) continue;
				Vec3 position;
				bool enabled = false;
				if (!ReadVec3(g_api.methods.transformGetPosition, light.transform, position) ||
					!TryReadBool(g_api.methods.behaviourGetEnabled, light.component, enabled)) continue;
				if (!firstLight) body += ',';
				firstLight = false;
				float intensity = 0.0f;
				const bool intensityRead = ReadFloat(g_api.methods.lightGetIntensity, light.component, intensity);
				float range = 0.0f, spotAngle = 0.0f;
				int cullingMask = 0, renderingLayerMask = 0;
				const bool rangeRead = ReadFloat(g_api.methods.lightGetRange, light.component, range);
				const bool angleRead = ReadFloat(g_api.methods.lightGetSpotAngle, light.component, spotAngle);
				const bool cullingRead = ReadInt(g_api.methods.lightGetCullingMask, light.component, cullingMask);
				const bool layerRead = ReadInt(g_api.methods.lightGetRenderingLayerMask, light.component, renderingLayerMask);
				Quat rotation;
				const bool rotationRead = ReadQuat(g_api.methods.transformGetRotation, light.transform, rotation);
				Vec3 aimPosition, aimTarget;
				ComputeActorRigPose(actor, role, aimPosition, aimTarget);
				body += "{\"id\":" + std::to_string(light.id) + ",\"role\":\"" + (role == 0 ? "key" : "rim") +
					"\",\"forward\":" + (rotationRead ? positionJson(RotateVector(rotation, Vec3{ 0, 0, 1 })) : "null") +
					",\"aimTarget\":" + (actor.lastBoundsTick != 0 ? positionJson(aimTarget) : "null") +
					",\"position\":" + positionJson(position) + ",\"enabled\":" + (enabled ? "true" : "false") +
					",\"intensity\":" + (intensityRead ? JsonNumber(intensity, 5) : "null") +
					",\"range\":" + (rangeRead ? JsonNumber(range, 5) : "null") +
					",\"spotAngle\":" + (angleRead ? JsonNumber(spotAngle, 5) : "null") +
					",\"cullingMask\":" + (cullingRead ? std::to_string(static_cast<uint32_t>(cullingMask)) : "null") +
					",\"renderingLayerMask\":" + (layerRead ? std::to_string(static_cast<uint32_t>(renderingLayerMask)) : "null") + "}";
			}
			body += "]}";
		}
		body += "]}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolFlash(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		double seconds = 2.0;
		double intensity = 6.0;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
		{
			if (const Json* value = parsed.Get("seconds")) seconds = value->Num(2.0);
			if (const Json* value = parsed.Get("intensity")) intensity = value->Num(6.0);
		}
		seconds = std::clamp(seconds, 0.2, 30.0);
		const float clamped = std::clamp(static_cast<float>(intensity), 0.0f, 50.0f);
		g_flashIntensity.store(clamped, std::memory_order_relaxed);
		g_flashUntil.store(GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000.0), std::memory_order_relaxed);
		Log("[LTM] autotools flash %.1fs intensity=%.1f", seconds, clamped);
		std::string body = "{\"ok\":true,\"seconds\":" + JsonNumber(seconds, 3) +
			",\"intensity\":" + JsonNumber(clamped, 3) + "}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolGain(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		double value = 10.0;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
		{
			if (const Json* item = parsed.Get("value")) value = item->Num(10.0);
		}
		const float clamped = std::clamp(static_cast<float>(value), 0.1f, 200.0f);
		g_gain.store(clamped, std::memory_order_relaxed);
		Log("[LTM] autotools gain=%.2f", clamped);
		std::string body = "{\"ok\":true,\"gain\":" + JsonNumber(clamped) + "}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolScan(void*, const char*, uint32_t capacity, char* out, uint32_t* required)
	{
		g_scanRequested.store(true, std::memory_order_relaxed);
		Log("[LTM] autotools scan requested");
		return ToolWriteJson("{\"ok\":true}", capacity, out, required);
	}

	// 自动化入口：把一份 tracks JSON 原样交给面板同一处理路径，
	// 让脚本能把 GakuStage 挂载的原生舞台灯加入灯组（含跨场景灯）。
	GakuStatus ToolTracksSet(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		if (!argsJson || !argsJson[0])
			return ToolWriteJson(R"({"ok":false,"error":"tracks payload required"})", capacity, out, required);
		Json parsed;
		if (!ParseJson(argsJson, parsed) || parsed.kind != Json::Object || !parsed.Get("tracks"))
			return ToolWriteJson(R"({"ok":false,"error":"expected {follow,tracks}"})", capacity, out, required);
		const std::string request = std::string(R"({"v":1,"id":9102,"type":"request","method":"lighting.tracks.set","params":)") +
			argsJson + '}';
		std::vector<char> buffer(std::max<size_t>(65536, request.size() + 4096), 0);
		uint32_t needed = 0;
		GakuStatus status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		if (status == GAKU_E_SIZE && needed > 0 && needed <= 8u * 1024u * 1024u)
		{
			buffer.assign(needed, '\0');
			status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		}
		Json response;
		const bool decoded = status == GAKU_OK && ParseJson(buffer.data(), response);
		const Json* success = decoded ? response.Get("ok") : nullptr;
		if (success && success->AsBool(false))
		{
			std::string body = R"({"ok":true,"tracks":)";
			{
				std::lock_guard<std::mutex> lock(g_mutex);
				body += std::to_string(g_tracks.size());
			}
			body += '}';
			return ToolWriteJson(body, capacity, out, required);
		}
		const Json* error = decoded ? response.Get("error") : nullptr;
		const Json* message = error ? error->Get("message") : nullptr;
		return ToolWriteJson("{\"ok\":false,\"error\":\"" +
			JsonEscape(message ? message->Str() : "tracks set failed") + "\"}", capacity, out, required);
	}

	GakuStatus ToolPresetRequest(const char* method, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		std::string name;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
		{
			if (const Json* value = parsed.Get("name")) name = value->Str();
		}
		if (name.empty()) return ToolWriteJson("{\"ok\":false,\"error\":\"name required\"}", capacity, out, required);
		const std::string request = std::string("{\"v\":1,\"id\":9001,\"type\":\"request\",\"method\":\"") + method +
			"\",\"params\":{\"name\":\"" + JsonEscape(name) + "\"}}";
		std::vector<char> buffer(4096, 0);
		uint32_t needed = 0;
		const GakuStatus status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		Json response;
		const bool decoded = status == GAKU_OK && ParseJson(buffer.data(), response);
		const Json* success = decoded ? response.Get("ok") : nullptr;
		const bool loaded = success && success->AsBool(false);
		std::string body = std::string("{\"ok\":") + (loaded ? "true" : "false") +
			",\"name\":\"" + JsonEscape(name) + "\",\"status\":" + std::to_string(static_cast<int>(status));
		if (!loaded)
		{
			const Json* error = decoded ? response.Get("error") : nullptr;
			const Json* message = error ? error->Get("message") : nullptr;
			body += ",\"error\":\"" + JsonEscape(message ? message->Str() : "Preset operation failed") + "\"";
		}
		body += "}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolPresetLoad(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		// AutoTools dispatches this entry point on the Unity thread.
		if (g_api.ready && g_hasActiveSceneHandle && ActiveSceneHandle() != g_lastActiveSceneHandle)
			return ToolWriteJson("{\"ok\":false,\"error\":\"场景切换中，请稍后重新载入预设\"}", capacity, out, required);
		return ToolPresetRequest("lighting.preset.load", argsJson, capacity, out, required);
	}

	GakuStatus ToolPresetSave(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		return ToolPresetRequest("lighting.preset.save", argsJson, capacity, out, required);
	}

	GakuStatus ToolLightLimit(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		Json args;
		if (!argsJson || !ParseJson(argsJson, args) || args.kind != Json::Object)
			return ToolWriteJson(R"({"ok":false,"error":"Invalid light budget parameters"})", capacity, out, required);
		if (const Json* limit = args.Get("limit"))
		{
			const double value = limit->Num(-1);
			if (!(value >= 4 && value <= kHardMaxCreatedLights) || std::floor(value) != value)
				return ToolWriteJson(R"({"ok":false,"error":"Light budget must be an integer from 4 to 32"})", capacity, out, required);
			g_lightLimit.store(static_cast<int>(value), std::memory_order_relaxed);
		}
		return ToolWriteJson("{\"ok\":true,\"limit\":" + std::to_string(g_lightLimit.load(std::memory_order_relaxed)) + '}',
			capacity, out, required);
	}

	GakuStatus ToolCreateLight(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		Json args;
		if (!argsJson || !ParseJson(argsJson, args) || args.kind != Json::Object)
			return ToolWriteJson("{\"ok\":false,\"error\":\"Invalid light parameters\"}", capacity, out, required);
		if (!g_api.ready || !g_hasActiveSceneHandle || ActorSuspendedBySceneChange() ||
			ActiveSceneHandle() != g_lastActiveSceneHandle)
			return ToolWriteJson("{\"ok\":false,\"error\":\"请等待场景载入完成\"}", capacity, out, required);
		const std::string request = std::string(R"({"v":1,"id":9020,"type":"request","method":"lighting.create","params":)") + argsJson + '}';
		char buffer[1024]{};
		uint32_t needed = 0;
		Json response;
		if (WebHandleMessage(nullptr, request.c_str(), sizeof(buffer), buffer, &needed) == GAKU_OK && ParseJson(buffer, response))
		{
			const Json* success = response.Get("ok");
			const Json* payload = response.Get("result");
			const Json* name = payload ? payload->Get("name") : nullptr;
			if (success && success->AsBool(false) && name)
				return ToolWriteJson("{\"ok\":true,\"name\":\"" + JsonEscape(name->Str()) + "\"}", capacity, out, required);
			const Json* error = response.Get("error");
			const Json* message = error ? error->Get("message") : nullptr;
			if (message)
				return ToolWriteJson("{\"ok\":false,\"error\":\"" + JsonEscape(message->Str()) + "\"}", capacity, out, required);
		}
		return ToolWriteJson("{\"ok\":false,\"error\":\"Light create request failed\"}", capacity, out, required);
	}

	GakuStatus ToolReset(void*, const char*, uint32_t capacity, char* out, uint32_t* required)
	{
		const char* request = "{\"v\":1,\"id\":9003,\"type\":\"request\",\"method\":\"lighting.reset\",\"params\":{}}";
		std::vector<char> buffer(1024, 0);
		uint32_t needed = 0;
		const GakuStatus status = WebHandleMessage(nullptr, request, static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		const std::string body = std::string("{\"ok\":") + (status == GAKU_OK ? "true" : "false") + "}";
		Log("[LTM] autotools reset status=%d", static_cast<int>(status));
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolDiag(void*, const char*, uint32_t capacity, char* out, uint32_t* required)
	{
		std::string body = "{\"lastCreate\":\"" + JsonEscape(g_lastCreateVerify) + "\"";
		body += ",\"setIntensity\":";
		body += g_api.methods.lightSetIntensity ? "true" : "false";
		body += ",\"setColor\":";
		body += g_api.methods.lightSetColor ? "true" : "false";
		body += ",\"setRange\":";
		body += g_api.methods.lightSetRange ? "true" : "false";
		body += ",\"setAngle\":";
		body += g_api.methods.lightSetSpotAngle ? "true" : "false";
		body += ",\"setName\":";
		body += g_api.methods.objectSetName ? "true" : "false";
		body += ",\"created\":" + std::to_string(g_createdIds.size());
		body += ",\"gain\":" + JsonNumber(g_gain.load(std::memory_order_relaxed), 2) + "}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolActorLight(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		// 原样转发参数：enabled/additive/strength/rimPower/color 都由 lighting.actor 解析。
		Json parsed;
		const bool objectArgs = argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object;
		const std::string params = objectArgs ? std::string(argsJson) : std::string("{}");
		const std::string request = std::string("{\"v\":1,\"id\":9004,\"type\":\"request\",\"method\":\"lighting.actor\",\"params\":") +
			params + "}";
		std::vector<char> buffer(2048, 0);
		uint32_t needed = 0;
		const GakuStatus status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		const std::string body = std::string("{\"ok\":") + (status == GAKU_OK ? "true" : "false") + "}";
		return ToolWriteJson(body, capacity, out, required);
	}

	// 诊断：枚举已加载的 Shader 名称，确认构建里有哪些可用于材质替换的着色器。
	void DumpLoadedShaders()
	{
		if (!g_api.objectClass || !g_api.shaderClass || !g_api.objectClassOf) { Log("[LTM] shader dump: missing classes"); return; }
		static void* findAllAll = nullptr;
		if (!findAllAll) findAllAll = Method(g_api.objectClass, "FindObjectsOfTypeAll", 1);
		if (!findAllAll) { Log("[LTM] shader dump: methods missing"); return; }
		void* typeArg = g_api.shaderTypeObject;
		if (!typeArg) { Log("[LTM] shader dump: no shader type object"); return; }
		void* args[]{ typeArg };
		const Invocation result = InvokeEx(nullptr, findAllAll, args);
		void* array = result.ok ? result.value : nullptr;
		if (!array) { Log("[LTM] shader dump: array null"); return; }
		const uintptr_t count = g_api.arrayLength ? g_api.arrayLength(array) : 0;
		void** items = reinterpret_cast<void**>(static_cast<char*>(array) + 0x20);
		int shown = 0;
		for (uintptr_t index = 0; index < count && shown < 120; ++index)
		{
			void* shader = items[index];
			if (!shader) continue;
			const std::string text = GetName(shader);
			if (text.empty()) continue;
			Log("[LTM] shader[%d] %s", shown, text.c_str());
			++shown;
		}
		Log("[LTM] shader dump total=%zu shown=%d", static_cast<size_t>(count), shown);
	}

	GakuStatus ToolShaderDump(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		DumpLoadedShaders();
		const std::string body = "{\"ok\":true}";
		return ToolWriteJson(body, capacity, out, required);
	}

	// 诊断：打印角色渲染器原材质的关键属性，用于确定贴图/颜色映射。
	void DumpActorMaterials()
	{
		void* actor = g_actorPointer.load(std::memory_order_relaxed);
		if (!actor || !IsAlive(actor)) { Log("[LTM] material dump: no actor"); return; }
		std::vector<void*> renderers;
		CollectActorRenderers(actor, renderers);
		static void* getSharedMaterial = nullptr;
		static void* getShader = nullptr;
		static void* hasProperty = nullptr;
		static void* getColor = nullptr;
		static void* getTexture = nullptr;
		if (!getSharedMaterial) getSharedMaterial = Method(g_api.rendererClass, "get_sharedMaterial", 0);
		if (!getShader) getShader = Method(g_api.materialClass, "get_shader", 0);
		if (!hasProperty) hasProperty = Method(g_api.materialClass, "HasProperty", 1);
		if (!getColor) getColor = Method(g_api.materialClass, "GetColor", 1);
		if (!getTexture) getTexture = Method(g_api.materialClass, "GetTexture", 1);
		Log("[LTM] material dump: renderers=%zu", renderers.size());
		for (size_t index = 0; index < renderers.size() && index < 10; ++index)
		{
			void* renderer = renderers[index];
			if (!renderer || !getSharedMaterial) continue;
			const Invocation materialResult = InvokeEx(renderer, getSharedMaterial, nullptr);
			void* material = materialResult.ok ? materialResult.value : nullptr;
			if (!material) continue;
			const std::string materialName = GetName(material);
			std::string shaderName;
			if (getShader)
			{
				const Invocation shaderResult = InvokeEx(material, getShader, nullptr);
				if (shaderResult.ok && shaderResult.value) shaderName = GetName(shaderResult.value);
			}
			Log("[LTM] mat[%zu] name='%s' shader='%s'", index, materialName.c_str(), shaderName.c_str());
			if (!hasProperty || !g_api.stringNew) continue;
			const char* props[] = { "_BaseMap", "_MainTex", "_BaseColor", "_Color", "_Metallic", "_Smoothness", "_Glossiness", "_SpecColor", "_BumpMap", "_EmissionMap" };
			for (const char* prop : props)
			{
				void* text = g_api.stringNew(prop);
				if (!text) continue;
				void* args[]{ text };
				const Invocation has = InvokeEx(material, hasProperty, args);
				const bool present = has.ok && has.value && g_api.unbox ? (*static_cast<const unsigned char*>(g_api.unbox(has.value)) != 0) : false;
				if (!present) continue;
				std::string extra;
				if (prop[1] == 'C' || prop[1] == 'B')
				{
					Color tint{ 0, 0, 0, 0 };
					if (getColor && ReadColor(getColor, material, tint))
					{
						char line[96]{};
						snprintf(line, sizeof(line), " color=(%.2f,%.2f,%.2f)", tint.r, tint.g, tint.b);
						extra = line;
					}
				}
				if (getTexture)
				{
					void* tex = InvokeEx(material, getTexture, args).value;
					if (tex) extra += " tex=1";
				}
				Log("[LTM]   prop %s present%s", prop, extra.c_str());
			}
		}
	}

	GakuStatus ToolMaterialDump(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		DumpActorMaterials();
		const std::string body = "{\"ok\":true}";
		return ToolWriteJson(body, capacity, out, required);
	}

	// 列出角色渲染器：名字、是否蒙皮、材质名、shader 名。
	void ListActorRenderers()
	{
		void* actor = g_actorPointer.load(std::memory_order_relaxed);
		if (!actor || !IsAlive(actor)) { Log("[LTM] mmd list: no actor"); return; }
		std::vector<void*> renderers;
		CollectActorRenderers(actor, renderers);
		static void* getSharedMaterial = nullptr;
		static void* getShader = nullptr;
		if (!getSharedMaterial) getSharedMaterial = Method(g_api.rendererClass, "get_sharedMaterial", 0);
		if (!getShader) getShader = Method(g_api.materialClass, "get_shader", 0);
		Log("[LTM] mmd list: renderers=%zu", renderers.size());
		for (size_t index = 0; index < renderers.size() && index < 24; ++index)
		{
			void* renderer = renderers[index];
			if (!renderer || !IsAlive(renderer)) { Log("[LTM] mmd[%zu] dead", index); continue; }
			void* klass = g_api.objectClassOf(renderer);
			std::string typeName = "?";
			if (klass)
			{
				using FnClassName = const char* (*)(void*);
				static FnClassName className = nullptr;
				if (!className) className = reinterpret_cast<FnClassName>(GetProcAddress(GetModuleHandleW(L"GameAssembly.dll"), "il2cpp_class_get_name"));
				if (className) { const char* text = className(klass); if (text) typeName = text; }
			}
			std::string materialName, shaderName;
			if (getSharedMaterial)
			{
				void* material = InvokeEx(renderer, getSharedMaterial, nullptr).value;
				if (material)
				{
					materialName = GetName(material);
					if (getShader)
					{
						void* shader = InvokeEx(material, getShader, nullptr).value;
						if (shader) shaderName = GetName(shader);
					}
				}
			}
			Log("[LTM] mmd[%zu] type=%s mat='%s' shader='%s'", index, typeName.c_str(), materialName.c_str(), shaderName.c_str());
		}
	}

	GakuStatus ToolMmdParams(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
		{
			if (const Json* v = parsed.Get("rimPower")) g_mmdRimPower = static_cast<float>(v->Num(g_mmdRimPower.load()));
			if (const Json* v = parsed.Get("rimStrength")) g_mmdRimStrength = static_cast<float>(v->Num(g_mmdRimStrength.load()));
			if (const Json* v = parsed.Get("ambient")) g_mmdAmbient = static_cast<float>(v->Num(g_mmdAmbient.load()));
			if (const Json* v = parsed.Get("fill")) g_mmdFillScale = static_cast<float>(v->Num(g_mmdFillScale.load()));
		}
		Log("[LTM] mmd params rimPower=%.2f rimStrength=%.2f ambient=%.2f fill=%.2f",
			g_mmdRimPower.load(), g_mmdRimStrength.load(), g_mmdAmbient.load(), g_mmdFillScale.load());
		char body[256]{};
		snprintf(body, sizeof(body),
			"{\"ok\":true,\"rimPower\":%.2f,\"rimStrength\":%.2f,\"ambient\":%.2f,\"fill\":%.2f}",
			g_mmdRimPower.load(), g_mmdRimStrength.load(), g_mmdAmbient.load(), g_mmdFillScale.load());
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolMmdSwap(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		int index = -1;
		bool enabled = true;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
		{
			if (const Json* value = parsed.Get("index")) index = static_cast<int>(value->Num(-1));
			if (const Json* value = parsed.Get("enabled")) enabled = value->AsBool(true);
		}
		g_mmdSwapOnlyIndex = index;
		Log("[LTM] mmd swap request index=%d enabled=%d", index, enabled ? 1 : 0);
		const std::string request = std::string("{\"v\":1,\"id\":9012,\"type\":\"request\",\"method\":\"lighting.mmdMaterials\",\"params\":{\"enabled\":") +
			(enabled ? "true" : "false") + "}}";
		std::vector<char> buffer(1024, 0);
		uint32_t needed = 0;
		const GakuStatus status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		const std::string body = std::string("{\"ok\":") + (status == GAKU_OK ? "true" : "false") + "}";
		return ToolWriteJson(body, capacity, out, required);
	}

	// 只读枚举 IL2CPP 类名，用于寻找游戏自身的资源加载类（不调用任何实例方法）。
	void DumpClassNames(const char* pattern)
	{
		using FnImageClassCount = size_t (*)(void*);
		using FnImageGetClass = void* (*)(void*, size_t);
		using FnClassName = const char* (*)(void*);
		using FnClassNamespace = const char* (*)(void*);
		HMODULE module = GetModuleHandleW(L"GameAssembly.dll");
		if (!module || !g_assemblies || !g_assemblyImage || !g_imageName) { Log("[LTM] class dump: unavailable"); return; }
		auto imageClassCount = reinterpret_cast<FnImageClassCount>(GetProcAddress(module, "il2cpp_image_get_class_count"));
		auto imageGetClass = reinterpret_cast<FnImageGetClass>(GetProcAddress(module, "il2cpp_image_get_class"));
		auto className = reinterpret_cast<FnClassName>(GetProcAddress(module, "il2cpp_class_get_name"));
		auto classNamespace = reinterpret_cast<FnClassNamespace>(GetProcAddress(module, "il2cpp_class_get_namespace"));
		if (!imageClassCount || !imageGetClass || !className) { Log("[LTM] class dump: exports missing"); return; }
		int shown = 0;
		for (size_t a = 0; a < g_assemblyCount && shown < 200; ++a)
		{
			if (!g_assemblies[a]) continue;
			void* image = g_assemblyImage(g_assemblies[a]);
			if (!image) continue;
			const size_t count = imageClassCount(image);
			for (size_t i = 0; i < count && shown < 200; ++i)
			{
				void* klass = imageGetClass(image, i);
				if (!klass) continue;
				const char* name = className(klass);
				if (!name) continue;
				if (pattern && pattern[0] && !strstr(name, pattern)) continue;
				const char* ns = classNamespace ? classNamespace(klass) : nullptr;
				Log("[LTM] cls %s%s%s", ns ? ns : "", (ns && ns[0]) ? "." : "", name);
				++shown;
			}
		}
		Log("[LTM] class dump: shown=%d pattern='%s'", shown, pattern ? pattern : "");
	}

	// 只读：打印指定类的方法签名（名称/参数个数）。
	void DumpClassMethods(const char* ns, const char* name)
	{
		using FnClassMethods = void* (*)(void*, void**);
		using FnMethodName = const char* (*)(void*);
		using FnParamCount = uint32_t (*)(void*);
		using FnFlags = uint32_t (*)(void*, uint32_t*);
		HMODULE module = GetModuleHandleW(L"GameAssembly.dll");
		if (!module) return;
		auto classMethods = reinterpret_cast<FnClassMethods>(GetProcAddress(module, "il2cpp_class_get_methods"));
		auto methodName = reinterpret_cast<FnMethodName>(GetProcAddress(module, "il2cpp_method_get_name"));
		auto paramCount = reinterpret_cast<FnParamCount>(GetProcAddress(module, "il2cpp_method_get_param_count"));
		auto flags = reinterpret_cast<FnFlags>(GetProcAddress(module, "il2cpp_method_get_flags"));
		if (!classMethods || !methodName || !paramCount) { Log("[LTM] method dump: exports missing"); return; }
		void* klass = FindClassAnywhere(ns, name);
		if (!klass) { Log("[LTM] method dump: class not found %s.%s", ns, name); return; }
		void* iter = nullptr;
		int shown = 0;
		while (void* method = classMethods(klass, &iter))
		{
			if (++shown > 80) break;
			const char* methodText = methodName(method);
			const uint32_t count = paramCount(method);
			const uint32_t flagBits = flags ? flags(method, nullptr) : 0;
			Log("[LTM] mtd %s(%u) flags=0x%x", methodText ? methodText : "?", count, flagBits);
		}
		Log("[LTM] method dump: %s.%s methods=%d", ns, name, shown);
	}

	GakuStatus ToolClassMethods(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		std::string ns, name;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
		{
			if (const Json* value = parsed.Get("ns")) ns = value->Str();
			if (const Json* value = parsed.Get("name")) name = value->Str();
		}
		DumpClassMethods(ns.c_str(), name.c_str());
		return ToolWriteJson("{\"ok\":true}", capacity, out, required);
	}

	GakuStatus ToolClassDump(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		std::string pattern;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
			if (const Json* value = parsed.Get("pattern")) pattern = value->Str();
		DumpClassNames(pattern.c_str());
		return ToolWriteJson("{\"ok\":true}", capacity, out, required);
	}

	GakuStatus ToolMmdList(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		ListActorRenderers();
		const std::string body = "{\"ok\":true}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolMmdMaterials(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		bool enabled = false;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
			if (const Json* value = parsed.Get("enabled")) enabled = value->AsBool(false);
		const std::string request = std::string("{\"v\":1,\"id\":9011,\"type\":\"request\",\"method\":\"lighting.mmdMaterials\",\"params\":{\"enabled\":") +
			(enabled ? "true" : "false") + "}}";
		std::vector<char> buffer(1024, 0);
		uint32_t needed = 0;
		const GakuStatus status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		Json response;
		const bool decoded = status == GAKU_OK && ParseJson(buffer.data(), response);
		const Json* success = decoded ? response.Get("ok") : nullptr;
		if (success && success->AsBool(false))
			return ToolWriteJson("{\"ok\":true}", capacity, out, required);
		const Json* error = decoded ? response.Get("error") : nullptr;
		const Json* message = error ? error->Get("message") : nullptr;
		const std::string body = "{\"ok\":false,\"error\":\"" +
			JsonEscape(message ? message->Str() : "MMD material request failed") + "\"}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolActorRigControl(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		Json parsed;
		if (!argsJson || !ParseJson(argsJson, parsed) || parsed.kind != Json::Object)
			return ToolWriteJson(R"({"ok":false,"error":"Invalid actor rig parameters"})", capacity, out, required);
		// Share one implementation with the panel instead of keeping a second settings path.
		const std::string request = std::string(R"({"v":1,"id":9011,"type":"request","method":"lighting.actorRigControl","params":)") +
			argsJson + '}';
		std::vector<char> buffer(1024, 0);
		uint32_t needed = 0;
		const GakuStatus status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		Json response;
		const bool decoded = status == GAKU_OK && ParseJson(buffer.data(), response);
		const Json* success = decoded ? response.Get("ok") : nullptr;
		if (success && success->AsBool(false)) return ToolWriteJson(std::string(buffer.data()), capacity, out, required);
		const Json* error = decoded ? response.Get("error") : nullptr;
		const Json* message = error ? error->Get("message") : nullptr;
		return ToolWriteJson("{\"ok\":false,\"error\":\"" +
			JsonEscape(message ? message->Str() : "actor rig control failed") + "\"}", capacity, out, required);
	}

	GakuStatus ToolActorMulti(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		bool enabled = false;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
			if (const Json* value = parsed.Get("enabled")) enabled = value->AsBool(false);
		const std::string request = std::string("{\"v\":1,\"id\":9010,\"type\":\"request\",\"method\":\"lighting.actorMulti\",\"params\":{\"enabled\":") +
			(enabled ? "true" : "false") + "}}";
		std::vector<char> buffer(1024, 0);
		uint32_t needed = 0;
		const GakuStatus status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		const std::string body = std::string("{\"ok\":") + (status == GAKU_OK ? "true" : "false") + ",\"enabled\":" + (enabled ? "true" : "false") + "}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolBeams(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		bool enabled = false;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
			if (const Json* value = parsed.Get("enabled")) enabled = value->AsBool(false);
		const std::string request = std::string("{\"v\":1,\"id\":9005,\"type\":\"request\",\"method\":\"lighting.beams\",\"params\":{\"enabled\":") +
			(enabled ? "true" : "false") + "}}";
		std::vector<char> buffer(1024, 0);
		uint32_t needed = 0;
		const GakuStatus status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		const std::string body = std::string("{\"ok\":") + (status == GAKU_OK ? "true" : "false") + "}";
		return ToolWriteJson(body, capacity, out, required);
	}

	GakuStatus ToolSceneDump(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		std::string keyword;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
			if (const Json* value = parsed.Get("keyword")) keyword = value->Str();
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_sceneDumpKeyword = keyword;
		}
		g_sceneDumpRequested.store(true, std::memory_order_relaxed);
		Log("[LTM] scene dump requested keyword='%s'", keyword.c_str());
		return ToolWriteJson("{\"ok\":true}", capacity, out, required);
	}

	GakuStatus ToolBeamTemplate(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		std::string name;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
			if (const Json* value = parsed.Get("name")) name = value->Str();
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			g_beamTemplateName = name;
		}
		Log("[LTM] beam template set to '%s'", name.c_str());
		return ToolWriteJson("{\"ok\":true}", capacity, out, required);
	}

	GakuStatus ToolPreview(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		double time = 0.0;
		bool hasTime = false;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
		{
			if (const Json* value = parsed.Get("time")) { time = value->Num(0.0); hasTime = true; }
		}
		const std::string request = std::string("{\"v\":1,\"id\":9007,\"type\":\"request\",\"method\":\"lighting.preview\",\"params\":{\"time\":") +
			JsonNumber(time, 17) + "}}";
		std::vector<char> buffer(1024, 0);
		uint32_t needed = 0;
		const GakuStatus status = hasTime ? WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed) : GAKU_E_INVALID_ARGUMENT;
		return ToolWriteJson(status == GAKU_OK ? "{\"ok\":true}" : "{\"ok\":false}", capacity, out, required);
	}

	GakuStatus ToolBeamTune(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		const std::string params = (argsJson && argsJson[0]) ? std::string(argsJson) : std::string("{}");
		const std::string request = std::string("{\"v\":1,\"id\":9006,\"type\":\"request\",\"method\":\"lighting.beamTune\",\"params\":") + params + "}";
		std::vector<char> buffer(1024, 0);
		uint32_t needed = 0;
		const GakuStatus status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		return ToolWriteJson(status == GAKU_OK ? "{\"ok\":true}" : "{\"ok\":false}", capacity, out, required);
	}

	GakuStatus ToolSceneLights(void*, const char* argsJson, uint32_t capacity, char* out, uint32_t* required)
	{
		bool enabled = false;
		Json parsed;
		if (argsJson && ParseJson(argsJson, parsed) && parsed.kind == Json::Object)
		{
			if (const Json* value = parsed.Get("enabled")) enabled = value->AsBool(false);
		}
		const std::string request = std::string("{\"v\":1,\"id\":9002,\"type\":\"request\",\"method\":\"lighting.sceneLights\",\"params\":{\"enabled\":") +
			(enabled ? "true" : "false") + "}}";
		std::vector<char> buffer(4096, 0);
		uint32_t needed = 0;
		const GakuStatus status = WebHandleMessage(nullptr, request.c_str(), static_cast<uint32_t>(buffer.size()), buffer.data(), &needed);
		const std::string body = std::string("{\"ok\":") + (status == GAKU_OK ? "true" : "false") + "}";
		return ToolWriteJson(body, capacity, out, required);
	}

	// 通过 GakuAutoTools 的插件工具注册表暴露只读/低风险控制，供自动化测试调用。
	void TryRegisterAutoTools()
	{
		if (g_autotoolsRegistered || !g_host || !g_host->queryService) return;
		static ULONGLONG lastAttempt = 0;
		if (GetTickCount64() - lastAttempt < 1000) return;
		lastAttempt = GetTickCount64();
		GakuAutoToolsRegistryV1 registry{};
		if (g_host->queryService(g_host->hostContext, GAKU_SERVICE_AUTOTOOLS_REGISTRY,
			GAKU_AUTOTOOLS_REGISTRY_VERSION, sizeof(registry), &registry) != GAKU_OK ||
			!registry.registerTool) return;

		struct ToolDef { const char* name; const char* description; const char* schema; GakuAutoToolsInvokeFn invoke; uint32_t thread; };
		const ToolDef tools[] = {
			{ "gakultm.diag", "Diagnostics: setter pointers and last created light readback",
			  "{\"type\":\"object\",\"properties\":{}}", &ToolDiag, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.state", "GakuLTM state: lights/tracks/motion/gain/overrides",
			  "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", &ToolState, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.lights_state", "List Unity lights with their scene handles, names and paths",
			  R"({"type":"object","properties":{},"additionalProperties":false})", &ToolLightsState, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.stage_fixtures", "Discover independently controllable fixtures in the mounted Stage scene",
			  R"({"type":"object","properties":{},"additionalProperties":false})", &ToolStageFixtures, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.stage_takeover", "Take over a stage fixture for the timeline",
			  R"({"type":"object","properties":{"id":{"type":"integer"}},"required":["id"],"additionalProperties":false})", &ToolStageTakeover, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.stage_release", "Release a taken-over stage light and restore its original values",
			  R"({"type":"object","properties":{"id":{"type":"integer"}},"required":["id"],"additionalProperties":false})", &ToolStageRelease, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.tracks_set", "Replace the lighting track list using the panel's own tracks.set path",
			  R"({"type":"object","properties":{"follow":{"type":"boolean"},"tracks":{"type":"array","items":{"type":"object"}}},"required":["tracks"],"additionalProperties":false})", &ToolTracksSet, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.stage_lighting_state", "Read mounted GakuStage scene handles and configured lighting masks",
			  R"({"type":"object","properties":{},"additionalProperties":false})", &ToolStageLightingState, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.tracks_state", "Read lighting tracks with their scene binding status",
			  "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", &ToolTracksState, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.created_light_state", "Read enabled state and intensity of plugin-owned Unity lights",
			  "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", &ToolCreatedLightState, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.light_limit", "Read or set the current created-light budget",
			  R"({"type":"object","properties":{"limit":{"type":"integer","minimum":4,"maximum":32}},"additionalProperties":false})", &ToolLightLimit, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.create_light", "Queue a light using the panel creation logic",
			  R"({"type":"object","properties":{"kind":{"enum":["point","spot"]},"intensity":{"type":"number"}},"additionalProperties":false})", &ToolCreateLight, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.actor_rig_state", "Read current actor roots and Unity rig light transforms",
			  "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", &ToolActorRigState, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.flash", "Flash all GakuLTM lights white for N seconds",
			  "{\"type\":\"object\",\"properties\":{\"seconds\":{\"type\":\"number\"},\"intensity\":{\"type\":\"number\"}}}", &ToolFlash, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.gain", "Set GakuLTM global brightness multiplier (0.1-200)",
			  "{\"type\":\"object\",\"properties\":{\"value\":{\"type\":\"number\"}},\"required\":[\"value\"]}", &ToolGain, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.scan", "Re-scan scene lights (same as the panel rescan button)",
			  "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", &ToolScan, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.preset_load", "Load a preset by file name from GakuLTM/presets",
			  "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},\"required\":[\"name\"]}", &ToolPresetLoad, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.preset_save", "Save the current lighting tracks to a named preset",
			  "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},\"required\":[\"name\"]}", &ToolPresetSave, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.actor_light", "Enable/disable additive actor lighting (additiveLightScale)",
			  "{\"type\":\"object\",\"properties\":{\"enabled\":{\"type\":\"boolean\"},\"additive\":{\"type\":\"number\"},\"strength\":{\"type\":\"number\"},\"rimPower\":{\"type\":\"number\"},\"color\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":3,\"maxItems\":4}},\"required\":[\"enabled\"]}", &ToolActorLight, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.mmd_params", "Tune mmd shader globals (rimPower/rimStrength/ambient/fill)",
			  "{\"type\":\"object\",\"properties\":{\"rimPower\":{\"type\":\"number\"},\"rimStrength\":{\"type\":\"number\"},\"ambient\":{\"type\":\"number\"},\"fill\":{\"type\":\"number\"}}}", &ToolMmdParams, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.mmd_swap", "Swap mmd material on one actor renderer by index (-1 = all)",
			  "{\"type\":\"object\",\"properties\":{\"index\":{\"type\":\"integer\"},\"enabled\":{\"type\":\"boolean\"}}}", &ToolMmdSwap, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.class_methods", "List methods of one IL2CPP class (read-only)",
			  "{\"type\":\"object\",\"properties\":{\"ns\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"}},\"required\":[\"ns\",\"name\"]}", &ToolClassMethods, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.class_dump", "List IL2CPP class names matching a substring (read-only)",
			  "{\"type\":\"object\",\"properties\":{\"pattern\":{\"type\":\"string\"}}}", &ToolClassDump, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.mmd_list", "List actor renderers with skinned/material/shader info",
			  "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", &ToolMmdList, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.material_dump", "Log actor renderer material properties (diagnostic)",
			  "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", &ToolMaterialDump, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.shader_dump", "Log all loaded shader names (diagnostic for material swap)",
			  "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", &ToolShaderDump, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.mmd_materials", "Prototype: swap actor body material to URP Lit so real lights shade it",
			  "{\"type\":\"object\",\"properties\":{\"enabled\":{\"type\":\"boolean\"}},\"required\":[\"enabled\"]}", &ToolMmdMaterials, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.actor_multi", "Enable per-actor key/rim rig lights for Live multi-idol scenes",
			  "{\"type\":\"object\",\"properties\":{\"enabled\":{\"type\":\"boolean\"}},\"required\":[\"enabled\"]}", &ToolActorMulti, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.actor_rig_control", "Set one actor's key/rim light enable and intensity",
			  "{\"type\":\"object\",\"properties\":{\"actorId\":{\"type\":\"integer\",\"minimum\":1},\"role\":{\"enum\":[\"key\",\"rim\"]},\"enabled\":{\"type\":\"boolean\"},\"intensity\":{\"type\":\"number\",\"minimum\":0,\"maximum\":20}},\"required\":[\"actorId\",\"role\"]}", &ToolActorRigControl, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.scene_dump", "Dump scene GameObjects matching keywords to the log",
			  "{\"type\":\"object\",\"properties\":{\"keyword\":{\"type\":\"string\"}},\"additionalProperties\":false}", &ToolSceneDump, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.beam_template", "Set preferred scene GameObject name to clone as light beam visual",
			  "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},\"required\":[\"name\"]}", &ToolBeamTemplate, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.preview", "Set GakuMotion preview time (seconds) for testing timeline-driven lights/beams",
			  "{\"type\":\"object\",\"properties\":{\"time\":{\"type\":\"number\"}},\"required\":[\"time\"]}", &ToolPreview, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.beam_tune", "Tune synthetic beam width and opacity",
			  "{\"type\":\"object\",\"properties\":{\"width\":{\"type\":\"number\"},\"alpha\":{\"type\":\"number\"}},\"additionalProperties\":false}", &ToolBeamTune, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.beams", "Allow cloning volumetric light beams in clean light mode (default off)",
			  "{\"type\":\"object\",\"properties\":{\"enabled\":{\"type\":\"boolean\"}},\"required\":[\"enabled\"]}", &ToolBeams, GAKU_AUTOTOOLS_THREAD_ANY },
			{ "gakultm.scene_lights", "Enable/disable takeover of non-GakuLTM scene lights",
			  "{\"type\":\"object\",\"properties\":{\"enabled\":{\"type\":\"boolean\"}},\"required\":[\"enabled\"]}", &ToolSceneLights, GAKU_AUTOTOOLS_THREAD_MAIN },
			{ "gakultm.reset", "Reset GakuLTM: clear tracks and disable/retain created lights (no Object.Destroy)",
			  "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}", &ToolReset, GAKU_AUTOTOOLS_THREAD_ANY },
		};
		int registered = 0;
		for (const ToolDef& tool : tools)
		{
			GakuAutoToolsToolDescV1 desc{};
			desc.abiVersion = GAKU_AUTOTOOLS_REGISTRY_VERSION;
			desc.structSize = sizeof(desc);
			desc.ownerPluginId = "gakultm";
			desc.name = tool.name;
			desc.description = tool.description;
			desc.inputSchemaJson = tool.schema;
			desc.executionThread = tool.thread;
			desc.invoke = tool.invoke;
			if (registry.registerTool(registry.context, &desc) == GAKU_OK) ++registered;
		}
		if (registered > 0)
		{
			g_autotoolsRegistry = registry;
			g_autotoolsRegistered = true;
			Log("[LTM] autotools registry: %d tool(s) registered", registered);
		}
	}

	bool OnUnityThread()
	{
		const DWORD id = g_unityThreadId.load(std::memory_order_relaxed);
		return id != 0 && id == GetCurrentThreadId();
	}

	// One sample for each runtime-ready Tick after the first. Durations include lock waits.
	struct TickAudit
	{
		using Clock = std::chrono::steady_clock;
		Clock::time_point started = Clock::now();
		~TickAudit()
		{
			constexpr int n = 300;
			static Clock::time_point previous{};
			static double gaps[n], work[n];
			static int used = 0;
			const auto prior = previous;
			previous = started;
			if (prior == Clock::time_point{}) return;
			using Ms = std::chrono::duration<double, std::milli>;
			gaps[used] = Ms(started - prior).count();
			work[used] = Ms(Clock::now() - started).count();
			if (++used != n) return;
			used = 0;
			std::sort(gaps, gaps + n);
			std::sort(work, work + n);
			// Nearest-rank percentiles (1-based rank, subtract 1 for the array index).
			constexpr int p95 = (95 * n + 99) / 100 - 1, p99 = (99 * n + 99) / 100 - 1;
			const double beamMs = g_beamUpdateMsTotal.exchange(0.0, std::memory_order_relaxed);
			const int calls = g_beamUpdateCount.exchange(0, std::memory_order_relaxed);
			const int renders = g_renderFrameCount.exchange(0, std::memory_order_relaxed);
			Log("[LTM] perf window samples=%d tickGapP95Ms=%.3f tickGapP99Ms=%.3f tickGapMaxMs=%.3f tickWorkP95Ms=%.3f tickWorkP99Ms=%.3f tickWorkMaxMs=%.3f beamTotalMs=%.3f beamCalls=%d renderCallbacks=%d",
				n, gaps[p95], gaps[p99], gaps[n - 1], work[p95], work[p99], work[n - 1], beamMs, calls, renders);
		}
	};

	void Tick(void*, float deltaTime)
	{
		if (g_unityThreadId.load(std::memory_order_relaxed) == 0)
			g_unityThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);
		if (!InitializeApi()) return;
		const TickAudit audit{};
		++g_tickCount;
        ReadNativeStage();
		const auto now = std::chrono::steady_clock::now();
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			if (changedTracks && stagePresent && (stageNow.mountStatus!=GAKU_STAGE_STATUS_LOADED || changedMount!=stageNow.activeStageId)) {
                changedTracks=0; stageNotice.clear();
            }
            if (g_stagePanel.stock) {
                if (!stageLoaded() || g_stagePanel.stage!=stageNow.activeStageId) {
                    localStage.invalidate();
                    moonSaved.clear();aimValid=false;stagePlaying=false;
                    DropExpiredStageLeasesLocked();
                    std::erase_if(g_lights, [](const LightInfo& light) { return IsStageFixtureLocked(light.id); });
                    g_stagePanel={}; stageNotice.clear();
                    g_stageScanHold=now+std::chrono::seconds(3); ++g_scanRevision;
                }
            } else if (g_stagePanel.scene)
            {
				GakuStageLightingStateV1 service{};
				GakuStageLightingSnapshotV1 snapshot{};
				if (!g_host || !g_host->queryService || g_host->queryService(g_host->hostContext,
					GAKU_STAGE_LIGHTING_STATE_SERVICE, GAKU_STAGE_LIGHTING_STATE_VERSION, sizeof(service), &service) != GAKU_OK ||
					!service.getSnapshot || service.getSnapshot(sizeof(snapshot), &snapshot) != GAKU_OK ||
					snapshot.timelineScene != g_stagePanel.scene)
				{
					DropExpiredStageLeasesLocked();
					std::erase_if(g_lights, [](const LightInfo& light) { return IsStageFixtureLocked(light.id); });
					g_stagePanel = {};
					g_stageScanHold = now + std::chrono::seconds(8);
					++g_scanRevision;
				}
			}
		}
		// 场景切换检测：旧场景里的场景灯/自建灯会随场景卸载被销毁，
		// 此时若继续 Apply / 接管 / 标记维护就会对已销毁的 UnityEngine 对象写属性，
		// 在受保护 GameAssembly 上表现为 GC 崩溃（GameAssembly+0x82AA770 等）。
		{
			const int activeScene = ActiveSceneHandle();
			if (activeScene == 0)
			{
				static bool loggedZero = false;
				if (!loggedZero) { loggedZero = true; Log("[LTM] active scene unavailable; pausing lighting updates"); }
				return;
			}
			if (g_hasActiveSceneHandle && activeScene != g_lastActiveSceneHandle)
			{
				std::lock_guard<std::mutex> lock(g_mutex);
				if (g_stagePanel.stock) {
                    localStage.invalidate();g_stagePanel={};changedTracks=0;stageNotice.clear();moonSaved.clear();aimValid=false;
                }
                g_lastSceneChangeTick.store(GetTickCount64(), std::memory_order_relaxed);
				Log("[LTM] scene changed %d -> %d; dropping stale lights=%zu tracks=%zu",
					g_lastActiveSceneHandle, activeScene, g_lights.size(), g_tracks.size());
				for (Track& old : g_tracks) g_retiredTracks.push_back(std::move(old));
				g_tracks.clear();
				g_createQueue.clear();
				g_deleteQueue.clear();
				g_disableQueue.clear();
				g_moveQueue.clear();
				g_sceneOverrideRequest.store(-1, std::memory_order_relaxed);
				ClearSceneLightReferencesLocked();
				g_createdIds.clear();
				g_beamIds.clear();
				g_rigOffsets.clear();
				g_markers.clear();
				g_sceneDimmed.clear();
				for (auto it = g_stageBeams.begin(); it != g_stageBeams.end();)
			DetachStageBeamLocked((it++)->first);
				g_snapshots.clear();
				g_appliedStatic.clear();
				g_appliedPose.clear();
				// 自建 Volume 是场景对象，会随场景卸载销毁；指针直接丢弃，不再触碰。
				g_actor.found = false;
				PublishActorInfo(false, "场景已切换，等待人物打光");
				g_actor.volumeObjects.clear();
				g_actor.volumeObject = nullptr;
				g_actor.volumeComponent = nullptr;
				ClearMmdMaterialsOnSceneChange();
				g_actor.nativeSets.clear();
				g_actor.nativeDiscovered = false;
				g_actor.nativeSceneHandle = 0;
				g_actor.classDefaultsCaptured = false;
				g_actorNativeCount.store(0, std::memory_order_relaxed);
				g_actor.adaptive = 1.0f;
				g_actor.adaptiveTarget = 1.0f;
				g_actor.adaptiveAt = 0;
				g_actor.adaptiveUpdateAt = 0;
				g_actorAdaptiveFactor.store(1.0f, std::memory_order_relaxed);
				g_actor.additive = {};
				for (int actorIndex = 0; actorIndex < 7; ++actorIndex)
				{
					g_actor.extra[actorIndex] = {};
					g_actor.extraValid[actorIndex] = false;
				}
				// 多人打光：自建补光灯随场景卸载销毁，只丢引用/清角色表，绝不再触碰对象。
				ResetActorMultiOnSceneChange();
				g_follow = false;
				g_followFlag.store(false, std::memory_order_relaxed);
				g_restorePose.store(false, std::memory_order_relaxed);
				g_previewValid = false;
				g_hasTransportSample = false;
				g_transport = {};
				g_sceneOverride.store(false, std::memory_order_relaxed);
				++g_trackRevision;
				++g_scanRevision;
				g_scanNotBefore = now; // 允许新场景重新扫描
				g_pendingAutoRescan = true;
				g_autoRescanAt = now + std::chrono::milliseconds(1500);
			}
			if (!g_hasActiveSceneHandle) Log("[LTM] active scene handle=%d", activeScene);
			g_lastActiveSceneHandle = activeScene;
			g_hasActiveSceneHandle = true;
		}
		RefreshCameraInfo();
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			ProcessQueuesLocked();
			for (Track& retired : g_retiredTracks)
			{
				UnrootHandle(retired.componentHandle);
				UnrootHandle(retired.transformHandle);
			}
			g_retiredTracks.clear();
		}
		if (g_pendingAutoRescan && now >= g_autoRescanAt)
		{
			g_pendingAutoRescan = false;
			g_scanRequested.store(true, std::memory_order_relaxed);
		}
		// 只在明确请求时扫描（面板打开、重新扫描、创建/删除、灯失效后的限频补扫）。
		// 不再做“面板打开就每 2.5 秒扫一次”，避免在场景加载/切换中途调用 FindObjectsOfType。
		const bool scanning = g_scanRequested.exchange(false, std::memory_order_relaxed);
		// Never call FindObjectsOfType while GakuStage is loading or unloading: the
		// scene is in flux and the guarded GameAssembly faults inside its GC check.
		bool stageChanging = stagePresent && stageNow.mountStatus==GAKU_STAGE_STATUS_LOADING;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			if (scanning && !stageChanging && g_stagePanel.scene && !g_stagePanel.stock)
			{
				GakuStageLightingStateV1 service{};
				GakuStageLightingSnapshotV1 snapshot{};
				stageChanging = !g_host || !g_host->queryService ||
					g_host->queryService(g_host->hostContext, GAKU_STAGE_LIGHTING_STATE_SERVICE,
						GAKU_STAGE_LIGHTING_STATE_VERSION, sizeof(service), &service) != GAKU_OK ||
					!service.getSnapshot || service.getSnapshot(sizeof(snapshot), &snapshot) != GAKU_OK ||
					snapshot.timelineScene != g_stagePanel.scene;
			}
		}
		if (scanning && (now < g_scanNotBefore || stageChanging || now < g_stageScanHold))
			g_scanRequested.store(true, std::memory_order_relaxed); // 冷却或舞台切换中，保留请求
		else if (scanning)
		{
			g_lastScan = now;
			g_scanNotBefore = now + std::chrono::milliseconds(2500);
			Log("[LTM] scan begin (requested)");
			std::vector<LightInfo> lights = ScanLights();
			Log("[LTM] scan lights=%zu", lights.size());
			std::lock_guard<std::mutex> lock(g_mutex);
			if (lights.empty() && !g_tracks.empty())
			{
				// 场景切换/加载中扫描到 0 盏灯：保留旧列表，等 4 秒后再试，避免打断加载。
				Log("[LTM] scan empty during transition; keeping previous list");
				g_scanNotBefore = now + std::chrono::seconds(4);
			}
			else
			{
				// 保留仍存活的自建灯（连同根句柄），其余旧条目释放句柄后丢弃
				for (LightInfo& previous : g_lights)
				{
					const bool keep = g_createdIds.count(previous.id) != 0 &&
						previous.component && IsAlive(previous.component);
					if (keep)
					{
						auto found = std::find_if(lights.begin(), lights.end(),
							[&](const LightInfo& entry) { return entry.id == previous.id && entry.component == previous.component; });
						if (found == lights.end())
						{
							lights.push_back(std::move(previous));
							continue;
						}
						// 扫描产生的新记录接管旧根句柄；旧记录绝不能先 Free。
						if (!found->componentHandle) found->componentHandle = previous.componentHandle;
						else if (previous.componentHandle) UnrootHandle(previous.componentHandle);
						if (!found->transformHandle) found->transformHandle = previous.transformHandle;
						else if (previous.transformHandle) UnrootHandle(previous.transformHandle);
						previous.componentHandle = 0;
						previous.transformHandle = 0;
						// 合成光柱记录必须把光柱字段带到扫描新记录上：
						// 否则“建灯后自动扫描”会把 beamSynthetic 冲掉，光柱永远不更新。
						if (previous.beamSynthetic)
						{
							found->beamSynthetic = true;
							found->beamObject = previous.beamObject;
							found->beamRenderer = previous.beamRenderer;
							found->beamMaterial = previous.beamMaterial;
							found->beamRadius = previous.beamRadius;
							found->beamHalfLength = previous.beamHalfLength;
							found->beamBaseRotation = previous.beamBaseRotation;
							found->beamBasePosition = previous.beamBasePosition;
							found->beamSceneHandle = previous.beamSceneHandle;
							found->beamPhase = previous.beamPhase;
							found->beamHandle = previous.beamHandle;
							found->beamRendererHandle = previous.beamRendererHandle;
							found->beamMaterialHandle = previous.beamMaterialHandle;
							previous.beamSynthetic = false;
							previous.beamObject = nullptr;
							previous.beamRenderer = nullptr;
							previous.beamMaterial = nullptr;
							previous.beamHandle = 0;
							previous.beamRendererHandle = 0;
							previous.beamMaterialHandle = 0;
						}
						continue;
					}
					UnrootHandle(previous.componentHandle);
					UnrootHandle(previous.transformHandle);
				}
				g_lights = std::move(lights);
				++g_scanRevision;
			}
			ResolveTracksLocked();
			if (!g_deferredCreates.empty() && !g_lights.empty())
			{
				// 当前扫描分支已经持有 g_mutex；不能再次获取非递归 mutex。
				for (CreateRequest& request : g_deferredCreates)
				{
					if (static_cast<int>(g_createdIds.size() + g_createQueue.size()) >= g_lightLimit.load(std::memory_order_relaxed)) break;
					g_createQueue.push_back(request);
				}
				Log("[LTM] deferred creates queued: %zu", g_createQueue.size());
				g_deferredCreates.clear();
			}
			if (g_sceneOverride.load(std::memory_order_relaxed))
				SetSceneLightsEnabledLocked(false);
		}
		else
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			ResolveTracksLocked();
		}

		UpdateStagePanel();

		if (g_sceneDumpRequested.exchange(false, std::memory_order_relaxed))
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			const std::vector<void*> objects = CollectSceneGameObjects(4000);
			std::string dumpKeyword;
			{
				dumpKeyword = g_sceneDumpKeyword;
			}
			const char* keywords[] = { "beam", "shaft", "volumetric", "glow", "neon", "lamp", "spot", "light", "geo" };
			int shown = 0;
			for (void* object : objects)
			{
				if (!object || !IsAlive(object)) continue;
				const std::string objectName = GetName(object);
				if (objectName.empty()) continue;
				std::string lowered;
				lowered.reserve(objectName.size());
				for (char ch : objectName) lowered.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(ch))));
				bool matched = !dumpKeyword.empty() && lowered.find(dumpKeyword) != std::string::npos;
				if (!matched && dumpKeyword.empty())
				{
					for (const char* keyword : keywords)
						if (lowered.find(keyword) != std::string::npos) { matched = true; break; }
				}
				if (!matched) continue;
				if (shown >= 300) break;
				++shown;
				int layer = -1;
				if (g_api.methods.goGetLayer)
				{
					const Invocation layerResult = InvokeEx(object, g_api.methods.goGetLayer, nullptr);
					if (layerResult.ok && layerResult.value && g_api.unbox)
						layer = *static_cast<const int*>(g_api.unbox(layerResult.value));
				}
				bool hasRenderer = GetComponentDirect(object, g_api.rendererTypeObject) != nullptr;
				Vec3 objectPosition;
				if (g_api.methods.gameObjectGetTransform)
				{
					void* transform = InvokeEx(object, g_api.methods.gameObjectGetTransform, nullptr).value;
					if (transform) ReadVec3(g_api.methods.transformGetPosition, transform, objectPosition);
				}
				Log("[LTM] SCENEDUMP name='%s' layer=%d renderer=%d pos=%.2f,%.2f,%.2f",
					objectName.c_str(), layer, hasRenderer ? 1 : 0, objectPosition.x, objectPosition.y, objectPosition.z);
			}
			Log("[LTM] scene dump done objects=%zu shown=%d", objects.size(), shown);
		}
		if (g_fullReset.exchange(false, std::memory_order_relaxed))
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			if (g_api.ready) RestoreAllLocked();
		}

		const auto phaseStart = std::chrono::steady_clock::now();
		PollTransport();
        Dmx::update();
		RefreshActorNamesFromMotion();
		const auto afterPoll = std::chrono::steady_clock::now();
		EnsureActorEntry();
		TryRegisterAutoTools();

		if (!g_renderFrameActive.load(std::memory_order_relaxed)) TryRegisterRenderFrame();
		const bool follow = g_followFlag.load(std::memory_order_relaxed);
		if (!follow && g_restorePose.exchange(false, std::memory_order_relaxed))
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			RestorePoseLocked();
		}
		{
			const auto afterApply = std::chrono::steady_clock::now();
			const auto pollMs = std::chrono::duration_cast<std::chrono::milliseconds>(afterPoll - phaseStart).count();
			const auto applyMs = std::chrono::duration_cast<std::chrono::milliseconds>(afterApply - afterPoll).count();
			static auto lastSlowLog = std::chrono::steady_clock::time_point{};
			if ((pollMs > 120 || applyMs > 120) &&
				(std::chrono::steady_clock::now() - lastSlowLog) > std::chrono::seconds(2))
			{
				lastSlowLog = std::chrono::steady_clock::now();
				Log("[LTM] slow tick poll=%lldms apply=%lldms lights=%zu tracks=%zu",
					static_cast<long long>(pollMs), static_cast<long long>(applyMs), g_lights.size(), g_tracks.size());
			}
		}
		if (const int ambientRequest = g_ambientDimRequest.exchange(-1, std::memory_order_relaxed); ambientRequest >= 0)
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			ApplyAmbientDimLocked(ambientRequest == 1);
		}
		if (const float recenter = g_rigRecenterRequest.exchange(-1.0f, std::memory_order_relaxed); recenter > 0.0f)
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			RecenerRigLocked(recenter, g_rigRecenterMode.load(std::memory_order_relaxed));
		}
		const int overrideRequest = g_sceneOverrideRequest.exchange(-1, std::memory_order_relaxed);
		if (overrideRequest >= 0)
		{
			g_sceneOverride.store(overrideRequest == 1, std::memory_order_relaxed);
			std::lock_guard<std::mutex> lock(g_mutex);
			const int changed = SetSceneLightsEnabledLocked(overrideRequest == 0);
			Log("[LTM] scene lights override request=%d changed=%d", overrideRequest, changed);
		}
		ApplyKeyboardMovement(deltaTime > 0.0f ? deltaTime : 0.016f);
		if (!RenderFrameHookActive()) MainThreadBeamUpdate();
		EnforceSceneOverride();
		MaintainMarkers();
		// Resource loading and material writes run after scene cleanup in Tick.
		MaintainMmdMaterials();
		if (RenderFrameHookActive()) return; // Actor 状态由 RenderFrame 回调独占维护
		MaintainActorLighting(); // 无可用渲染钩子时，Tick 作为唯一回退执行路径
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			DropExpiredStageLeasesLocked();
			ApplyStaticsLocked();
			if (g_follow) ApplyPoseLocked(false); else if (!moonSaved.empty()) MoonUpdate(true);
		}
		ApplyActorLightingWrites();
		MaintainActorMulti(); // 无可用渲染钩子时，多人打光与单人路径共用 Tick 回退
	}

	void OnDesktopUi(void*) {}

	void Shutdown(void*)
	{
        {std::lock_guard<std::mutex> lock(g_mutex);Dmx::stop("已关闭");}
		if (g_host && g_host->queryService)
		{
			static GakuRenderFrameService renderService{};
			if (g_host->queryService(g_host->hostContext, GAKU_SERVICE_RENDER_FRAME,
				GAKU_SERVICE_VERSION, sizeof(renderService), &renderService) == GAKU_OK &&
				renderService.unregisterObserver)
				renderService.unregisterObserver(renderService.context);
		}
		// GakuLoader 不保证 Shutdown 在 Unity 主线程调用。若不在主线程，
		// 不做任何 Unity 访问/GCHandle 操作（进程退出时由 Unity 自行清理）。
		if (!OnUnityThread())
		{
			Log("[LTM] shutdown on non-main thread; skipping Unity cleanup");
			return;
		}
		RestoreActorLightingNow();
		DestroyAllMarkers();
		std::lock_guard<std::mutex> lock(g_mutex);
		if (g_api.ready) RestoreAllLocked();
		g_tracks.clear();
		g_lights.clear();
	}
}

namespace
{
	const char* kMaintainers[] = { "GakuLTM" };
	const GakuPluginLocalizedTextV1 kSummaries[] = {
		{ "zh-Hans", "Live 灯光台，支持原生灯具接管，跟随 GakuMotion 或 GakuStage 2.0 时间轴" },
		{ "en", "Live lighting desk with native fixtures and GakuMotion or GakuStage 2.0 timing" }
	};
	const GakuPluginMetadataV1 kMetadata = {
		GAKU_METADATA_ABI_VERSION, sizeof(GakuPluginMetadataV1),
		"", 1, 0, kMaintainers,
		"", "dev",
		"Live 灯光台，联动 GakuMotion 和 GakuStage 2.0",
		2, 0, kSummaries,
		"", "", "",
		"MIT", "1.1.0", 0, 0, nullptr, 0, 0, nullptr
	};
}

extern "C" GAKU_PLUGIN_EXPORT GakuStatus GakuPlugin_QueryMetadata(
	uint32_t requestedAbi, uint32_t outputSize, GakuPluginMetadataV1* output)
{
	if (requestedAbi != GAKU_METADATA_ABI_VERSION) return GAKU_E_VERSION;
	if (!output) return GAKU_E_INVALID_ARGUMENT;
	if (outputSize < sizeof(GakuPluginMetadataV1)) return GAKU_E_SIZE;
	*output = kMetadata;
	return GAKU_OK;
}

extern "C" GAKU_PLUGIN_EXPORT GakuStatus GakuPlugin_Query(
	uint32_t requestedAbi, uint32_t outputSize, GakuPluginDescriptor* output)
{
	if (requestedAbi != GAKU_ABI_VERSION) return GAKU_E_VERSION;
	if (!output) return GAKU_E_INVALID_ARGUMENT;
	if (outputSize < sizeof(GakuPluginDescriptor)) return GAKU_E_SIZE;
	const GakuPluginDescriptor descriptor{ GAKU_ABI_VERSION, sizeof(GakuPluginDescriptor),
		"gakultm", "GakuLTM 灯光台", kLtmVersion,
		Activate, RuntimeReady, Tick, nullptr, nullptr, Shutdown };
	*output = descriptor;
	return GAKU_OK;
}
