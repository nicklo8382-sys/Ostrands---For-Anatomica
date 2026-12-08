#pragma once

// 0.8.0.9i: DeepFit (1.2.16+) - what his mouth is doing, from the mod that moves it: his lips as they really are (on any
// head DeepFit fits - High Poly Head, COR, vanilla...), how open, how well they seal on the shaft, when he gags and swallows
namespace OStrands::DeepFitBridge
{
	struct Mouth
	{
		RE::NiPoint3 lips[4];       // upper, lower, left corner, right corner (world)
		float        open{ 0.0f };  // 0-1
		float        depth{ 0.0f }; // units past his lips
		float        seal{ -1.0f }; // 0-1 (-1: not known)
		float        sinceGag{ 1e6f }, sinceGulp{ 1e6f };
		bool         in{ false };   // the shaft in his mouth
	};

	void        Connect();
	bool        Connected();
	bool        MouthOf(RE::Actor* a_actor, Mouth& a_mouth);
	float       PopOf(RE::Actor* a_actor);
	void        SetMouthFull(RE::Actor* a_actor, float a_full);   // 0.8.0.9l: how full his mouth is (0-1.5) - DeepFit fills his cheeks   // 0.8.0.9j: seconds since a knot / flared head popped out of his lips (-1: not known)
	std::string Describe();
}
