#include "DeepFitBridge.h"

#include <format>

namespace OStrands::DeepFitBridge
{
	namespace
	{
		using ApiVersionFn = int (*)();
		using MouthStateFn = bool (*)(RE::Actor*, float*);
		int          g_version = 0;
		MouthStateFn g_state = nullptr;
		using MouthPopFn = float (*)(RE::Actor*);
		MouthPopFn   g_pop = nullptr;
		using MouthFullFn = void (*)(RE::Actor*, float);
		MouthFullFn  g_full = nullptr;   // 0.8.0.9l (DeepFit API 4)
	}

	void Connect()
	{
		auto* module = REX::W32::GetModuleHandleW(L"DeepFit.dll");
		if (!module) {
			logger::info("DeepFit not found; mouths come from the skeleton");
			return;
		}
		if (auto fn = reinterpret_cast<ApiVersionFn>(REX::W32::GetProcAddress(module, "DeepFit_ApiVersion"))) {
			g_version = fn();
		}
		if (g_version >= 2) {
			g_state = reinterpret_cast<MouthStateFn>(REX::W32::GetProcAddress(module, "DeepFit_MouthState"));
		}
		if (g_version >= 3) {
			g_pop = reinterpret_cast<MouthPopFn>(REX::W32::GetProcAddress(module, "DeepFit_MouthPop"));
		}
		if (g_version >= 4) {
			g_full = reinterpret_cast<MouthFullFn>(REX::W32::GetProcAddress(module, "DeepFit_SetMouthFull"));
		}
		logger::info("DeepFit {}: {}", g_version, g_state ? "linked - lips, seal, gags and swallows come from DeepFit" : "too old to link (1.2.16 or newer)");
	}

	bool Connected() { return g_state != nullptr; }

	bool MouthOf(RE::Actor* a_actor, Mouth& a_mouth)
	{
		if (!g_state || !a_actor) {
			return false;
		}
		float out[18]{};
		if (!g_state(a_actor, out)) {
			return false;
		}
		for (int q = 0; q < 4; ++q) {
			a_mouth.lips[q] = { out[q * 3], out[q * 3 + 1], out[q * 3 + 2] };
		}
		a_mouth.open = out[12];
		a_mouth.depth = out[13];
		a_mouth.seal = out[14];
		a_mouth.sinceGag = out[15];
		a_mouth.sinceGulp = out[16];
		a_mouth.in = out[17] > 0.5f;
		return true;
	}

	float PopOf(RE::Actor* a_actor)
	{
		return g_pop && a_actor ? g_pop(a_actor) : -1.0f;
	}

	void SetMouthFull(RE::Actor* a_actor, float a_full)
	{
		if (g_full && a_actor) {
			g_full(a_actor, a_full);
		}
	}

	std::string Describe()
	{
		return g_state ? std::string("DeepFit: linked (its lips, seal, gags and swallows)") :
		       g_version > 0 ? std::format("DeepFit: found (API {}), too old to link - 1.2.16 or newer", g_version) : std::string("DeepFit: not found");
	}
}
