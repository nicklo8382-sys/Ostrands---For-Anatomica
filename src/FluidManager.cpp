#include "FluidManager.h"
#include "DeepFitBridge.h"

#include "AnatomicaBridge.h"
#include "Body.h"
#include "Colossal.h"
#include "Stains.h"
#include "Anatomy.h"
#include "Revealing.h"
#include "Settings.h"
#include "SexLabBridge.h"
#include "fluid/Clusters.h"

#include <filesystem>
#include <format>
#include <fstream>
#include <numbers>
#include <unordered_set>

namespace OStrands
{
	using namespace Anatomy;

	namespace
	{
		constexpr float       kUnitsPerMeter = 70.0f;
		constexpr float       kSpacing = 0.006f;
		constexpr float       kVolume = kSpacing * kSpacing * kSpacing;
		constexpr float       kKernel = 2.0f * kSpacing;
		constexpr float       kThreshold = 1.75f;
		constexpr float       kBulkEnter = 3.0f;
		constexpr float       kBulkLeave = 2.5f;
		constexpr float       kCovered = 0.3f;
		constexpr float       kMaxRise = 0.35f;      // 0.8.0.9j: the most a spurt into the air points up (sine of ~20 degrees)
		constexpr float       kBurstMax = 1.0f;      // 0.8.0.9i: the fastest a mouth burst leaves the lips (m/s)
		constexpr float       kHoverFade = 1.5f;     // 0.8.0.9i: seconds hanging still in mid-air before a drop fades out
		constexpr float       kSettleSpeed = 0.15f;  // 0.8.0.9i: a small drop on the floor slower than this (m/s) is settled
		constexpr float       kMergeReach = 0.04f;   // 0.8.0.9i: a puddle this close (m) - a small drop runs into it
		constexpr float       kMergeSpeed = 0.12f;   // 0.8.0.9i: ... this fast (m/s)
		constexpr float       kPieceRadius = 4.0f * kSpacing;
		constexpr float       kSlotSpacing = 0.9f;
		constexpr float       kDribbleSpacing = 0.6f;
		constexpr std::size_t kBlobMinimum = 6;
		constexpr float       kSmoothing = 0.05f;
		constexpr float       kStep = 1.0f / 120.0f;
		constexpr int         kMaxSteps = 6;
		constexpr std::size_t kMaxDomains = 6;
		constexpr std::size_t kMaxBlobs = 96;
		constexpr std::size_t kMaxRopes = 64;
		constexpr int         kClonesPerFrame = 2;
		constexpr std::size_t kMaxDebugShapes = 256;
		constexpr float       kDomainReach = 300.0f;
		constexpr float       kDomainStep = 80.0f;
		constexpr float       kGroundAbove = 80.0f;
		constexpr float       kGroundBelow = 300.0f;
		constexpr int         kGroundBudget = 24;
		constexpr float       kStreak = 1.5f;
		constexpr float       kStreakStart = 0.3f;
		constexpr float       kMaxStretch = 3.0f;
		constexpr float       kSquash = 0.45f;
		constexpr float       kGlobDisc = 0.8f;
		constexpr float       kGroundSearch = 400.0f;
		constexpr float       kLoadMemory = 6.0f;
		constexpr float       kNozzleOffset = 0.4f;
		constexpr float       kMaxNozzleSpeed = 2.0f;
		constexpr float       kDryLoad = 0.01f;
		constexpr float       kTypicalLoad = 0.2f;
		constexpr float       kAfterScene = 1.0f;
		constexpr float       kHangTime = 4.0f;
		constexpr float       kCarry = 0.6f;
		constexpr float       kCarrySmoothing = 0.08f;
		constexpr float       kTailStart = 0.55f;
		constexpr float       kTailSlowdown = 0.85f;
		constexpr float       kOozeSpeed = 0.15f;
		constexpr float       kHoleRadius = 2.0f;
		constexpr float       kNozzleHole = 1.0f;
		constexpr float       kSkinCell = 0.07f;
		constexpr float       kSkinMargin = 0.3f;
		constexpr std::size_t kWrapDots = 90;
		constexpr float       kSpinning = 4.0f * std::numbers::pi_v<float>;
		constexpr float       kExitDepth = 0.6f;
		constexpr float       kGushShare = 0.35f;
		constexpr float       kGushRate = 40.0f;
		constexpr float       kSeep = 0.03f;
		constexpr float       kLeak = 0.12f;
		constexpr float       kLeakSpeed = 0.1f;
		constexpr float       kReservoirLife = 90.0f;
		constexpr float       kDressedGrace = 2.5f;
		constexpr int         kGlobMin = 12;
		constexpr int         kGlobMax = 40;
		constexpr float       kMarkerRadius = 0.35f;
		constexpr float       kPointerLength = 3.0f;

		float Taper(float a_progress)
		{
			const float t = std::clamp((a_progress - kTailStart) / (1.0f - kTailStart), 0.0f, 1.0f);
			return 1.0f - kTailSlowdown * t * t * (3.0f - 2.0f * t);
		}

		constexpr const char* kBlobPath = "OStrands\\semen_blob.nif";
		constexpr const char* kRopePath = "OStrands\\semen_rope.nif";
		constexpr const char* kCollisionPath = "OStrands\\collision.nif";

		using Vec3 = Fluid::Vec3;

		struct MeshNames
		{
			RE::BSFixedString blobShape{ "BlobShape" };
			RE::BSFixedString ropeShape{ "RopeShape" };

			static const MeshNames& Get()
			{
				static const MeshNames names;
				return names;
			}
		};

		RE::NiPoint3 Normalized(RE::NiPoint3 v, const RE::NiPoint3& fallback)
		{
			return v.Unitize() > 1e-5f ? v : fallback;
		}

		Vec3 ToVec(const RE::NiPoint3& a_point) { return { a_point.x, a_point.y, a_point.z }; }

		Fluid::Parameters SemenParameters(bool a_creature = false)
		{
			const auto& settings = Settings::Get();
			const auto  profile = settings.Semen(a_creature);
			return { 4, profile.cohesion, profile.viscosity, 9.81f, profile.stretch, 30.0f, settings.semenStickiness };
		}

		bool DefaultColour(const std::array<float, 3>& a_colour)
		{
			constexpr std::array<float, 3> base{ 236.0f / 255.0f, 233.0f / 255.0f, 222.0f / 255.0f };
			for (std::size_t c = 0; c < 3; ++c) {
				if (std::abs(a_colour[c] - base[c]) > 1.5f / 255.0f) {
					return false;
				}
			}
			return true;
		}

		// a solid-colour copy of semen.dds (8x8 BGRA with mips), written once per colour into Data\textures\OStrands\Tint
		std::string TintTexture(const std::array<float, 3>& a_colour)
		{
			if (DefaultColour(a_colour)) {
				return {};
			}
			static std::unordered_map<std::uint32_t, std::string> made;
			const auto byte = [](float a_value) { return static_cast<std::uint8_t>(std::lround(std::clamp(a_value, 0.0f, 1.0f) * 255.0f)); };
			const std::uint8_t r = byte(a_colour[0]), g = byte(a_colour[1]), b = byte(a_colour[2]);
			const std::uint32_t key = (static_cast<std::uint32_t>(r) << 16) | (static_cast<std::uint32_t>(g) << 8) | b;
			if (auto it = made.find(key); it != made.end()) {
				return it->second;
			}
			const std::string name = std::format("semen_{:02X}{:02X}{:02X}.dds", r, g, b);
			const std::filesystem::path path = std::filesystem::path("Data/textures/OStrands/Tint") / name;
			std::error_code error;
			if (!std::filesystem::exists(path, error)) {
				std::filesystem::create_directories(path.parent_path(), error);
				std::vector<std::uint8_t> file;
				const auto u32 = [&](std::uint32_t a_value) {
					for (int i = 0; i < 4; ++i) {
						file.push_back(static_cast<std::uint8_t>(a_value >> (8 * i)));
					}
				};
				file.insert(file.end(), { 'D', 'D', 'S', ' ' });
				u32(124);
				u32(0x1 | 0x2 | 0x4 | 0x8 | 0x1000 | 0x20000);
				u32(8);
				u32(8);
				u32(32);
				u32(0);
				u32(4);
				file.insert(file.end(), 44, 0);
				u32(32);
				u32(0x41);
				u32(0);
				u32(32);
				u32(0x00FF0000);
				u32(0x0000FF00);
				u32(0x000000FF);
				u32(0xFF000000);
				u32(0x1000 | 0x8 | 0x400000);
				for (int i = 0; i < 4; ++i) {
					u32(0);
				}
				for (int size = 8; size >= 1; size /= 2) {
					for (int pixel = 0; pixel < size * size; ++pixel) {
						file.insert(file.end(), { b, g, r, 255 });
					}
				}
				std::ofstream out(path, std::ios::binary | std::ios::trunc);
				out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
				if (!out) {
					logger::warn("could not write {}; that semen colour stays the default", path.string());
					made.emplace(key, std::string{});
					return {};
				}
			}
			std::string texture = "textures\\OStrands\\Tint\\" + name;
			made.emplace(key, texture);
			return texture;
		}

		const char* OpeningName(Opening a_opening)
		{
			return a_opening == Opening::kVagina ? "vagina" : a_opening == Opening::kAnus ? "anus" : "mouth";
		}

		// 0.8.0.9l: a point on the line where his lips close (through the upper lip, the corners and the lower lip - the mouth's
		// four rim points: upper, lower, right corner, left corner); a_angle < 0: its middle
		template <class P>
		RE::NiPoint3 RingPoint(const std::vector<P>& a_rim, float a_angle)
		{
			const RE::NiPoint3 up = a_rim[0].World(), lo = a_rim[1].World(), cr = a_rim[2].World(), cl = a_rim[3].World();
			const RE::NiPoint3 mid = (up + lo + cr + cl) * 0.25f;
			if (a_angle < 0.0f) {
				return mid;
			}
			const float c = std::cos(a_angle), s = std::sin(a_angle);
			return mid + (c >= 0.0f ? (cr - mid) * c : (cl - mid) * -c) + (s >= 0.0f ? (up - mid) * s : (lo - mid) * -s);
		}

		bool TipInside(RE::Actor* a_giver, const RE::NiPoint3& a_center, const RE::NiPoint3& a_inward)
		{
			const auto tip = Body::TipOf(a_giver);
			return tip && (tip->point - a_center).Dot(a_inward) > 0.0f;
		}

		RE::NiPoint3 ToPoint(Vec3 a_vec) { return { a_vec.x, a_vec.y, a_vec.z }; }

		RE::NiMatrix3 Rotation(const GeometryMath::Frame& a_frame)
		{
			const auto& [x, y, z] = a_frame;
			RE::NiMatrix3 m;
			m.entry[0][0] = x.x; m.entry[1][0] = x.y; m.entry[2][0] = x.z;
			m.entry[0][1] = y.x; m.entry[1][1] = y.y; m.entry[2][1] = y.z;
			m.entry[0][2] = z.x; m.entry[1][2] = z.y; m.entry[2][2] = z.z;
			return m;
		}

		RE::NiMatrix3 ArcRotation(Vec3 a_from, Vec3 a_to)
		{
			RE::NiMatrix3 m;
			const float   c = Fluid::Dot(a_from, a_to);
			if (c < -0.999f) {
				Vec3 axis = std::abs(a_from.x) < 0.9f ? Vec3{ 1.0f, 0.0f, 0.0f } : Vec3{ 0.0f, 1.0f, 0.0f };
				axis = Fluid::Normalize(axis - a_from * Fluid::Dot(axis, a_from), { 0.0f, 0.0f, 1.0f });
				const float a[3]{ axis.x, axis.y, axis.z };
				for (int r = 0; r < 3; ++r) {
					for (int col = 0; col < 3; ++col) {
						m.entry[r][col] = 2.0f * a[r] * a[col] - (r == col ? 1.0f : 0.0f);
					}
				}
				return m;
			}
			const Vec3  v = Fluid::Cross(a_from, a_to);
			const float k = 1.0f / (1.0f + c);
			m.entry[0][0] = 1.0f - k * (v.y * v.y + v.z * v.z);
			m.entry[0][1] = -v.z + k * v.x * v.y;
			m.entry[0][2] = v.y + k * v.x * v.z;
			m.entry[1][0] = v.z + k * v.x * v.y;
			m.entry[1][1] = 1.0f - k * (v.x * v.x + v.z * v.z);
			m.entry[1][2] = -v.x + k * v.y * v.z;
			m.entry[2][0] = -v.y + k * v.x * v.z;
			m.entry[2][1] = v.x + k * v.y * v.z;
			m.entry[2][2] = 1.0f - k * (v.x * v.x + v.y * v.y);
			return m;
		}

		std::string g_lastHit;   // 0.8.0.9o: what the last floor search stopped on (debug log)
		std::optional<float> CastDown(RE::bhkWorld* a_world, RE::NiPoint3 a_from, const RE::NiPoint3& a_to)
		{
			g_lastHit.clear();
			RE::bhkWorld* world = a_world;
			if (!world) {
				return std::nullopt;
			}
			const float          scale = RE::bhkWorld::GetWorldScale();
			const RE::NiPoint3   to = a_to;
			RE::NiPoint3         from = a_from;
			RE::BSReadLockGuard  guard(world->worldLock);
			for (int attempt = 0; attempt < 32 && from.z > to.z; ++attempt) {
				RE::bhkPickData pick{};
				pick.rayInput.from = RE::hkVector4(from * scale);
				pick.rayInput.to = RE::hkVector4(to * scale);
				pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kCameraPick);
				pick.rayInput.enableShapeCollectionFilter = true;
				if (!world->PickObject(pick) || !pick.rayOutput.HasHit() || !pick.rayOutput.rootCollidable) {
					return std::nullopt;
				}
				const float fraction = pick.rayOutput.hitFraction;
				if (!std::isfinite(fraction) || fraction < 0.0f || fraction > 1.0f) {
					return std::nullopt;
				}
				const RE::NiPoint3 hit = from + (to - from) * fraction;
				const auto&        collidable = *pick.rayOutput.rootCollidable;
				const auto         layer = collidable.GetCollisionLayer();
				auto*              ref = RE::TESHavokUtilities::FindCollidableRef(collidable);
				// 0.8.0.9p: only something a fluid can lie on - static, terrain, ground, furniture and clutter, trees, water, debris.
				// Anything else (triggers, zones, detection and vision shapes, invisible walls - another mod's invisible "NPCVision"
				// shape, layer 54, held a pool 50 units over the floor) is passed through, as actors are
				const int  ln = static_cast<int>(layer);
				const bool lieOn = ln == 0 || ln == 1 || ln == 2 || ln == 3 || ln == 4 || ln == 9 || ln == 10 || ln == 11 || ln == 13 || ln == 14 ||
				                   ln == 17 || ln == 19 || ln == 20 || ln == 25 || ln == 28 || ln == 29 || ln == 31;
				if (!lieOn && Settings::Get().debugLog) {
					static int told = 0;
					if (told < 20) {
						++told;
						const char* nm = ref ? ref->GetDisplayFullName() : nullptr;
						logger::info("floor search: passed through layer {} {}{:08X} (not something to lie on)", ln, nm && *nm ? std::string(nm) + " " : std::string(), ref ? ref->GetFormID() : 0u);
					}
				}
				if (!lieOn || (ref && ref->As<RE::Actor>()) || layer == RE::COL_LAYER::kBiped || layer == RE::COL_LAYER::kCharController ||
					layer == RE::COL_LAYER::kBipedNoCC || layer == RE::COL_LAYER::kDeadBip) {
					from = hit - RE::NiPoint3{ 0.0f, 0.0f, 2.0f };
					continue;
				}
				if (Settings::Get().debugLog) {
					const char* nm = ref ? ref->GetDisplayFullName() : nullptr;
					g_lastHit = std::format("layer {} {}{:08X}", static_cast<int>(layer), nm && *nm ? std::string(nm) + " " : std::string(), ref ? ref->GetFormID() : 0u);
				}
				return hit.z;
			}
			return std::nullopt;
		}

		std::optional<float> GroundBelow(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_point)
		{
			return CastDown(a_cell ? a_cell->GetbhkWorld() : nullptr, a_point, a_point - RE::NiPoint3{ 0.0f, 0.0f, kGroundSearch });
		}

		Vec3 Stretch(Vec3 a_value, Vec3 a_axis, float a_factor)
		{
			const float side = 1.0f / std::sqrt(a_factor);
			return a_value * side + a_axis * (Fluid::Dot(a_value, a_axis) * (a_factor - side));
		}
	}

	FluidManager& FluidManager::Get()
	{
		static FluidManager manager;
		return manager;
	}

	void FluidManager::SetOCum(bool a_installed)
	{
		_ocum = a_installed;
	}

	void FluidManager::SetSexLab(bool a_installed)
	{
		_sexlab = a_installed;
	}

	void FluidManager::Climax(std::int32_t a_thread, RE::ActorHandle a_actor, std::vector<Pair> a_pairs, std::vector<RE::ActorHandle> a_actors)
	{
		std::scoped_lock guard(_lock);
		_pending.push_back({ Event::Type::kClimax, a_thread, a_actor, std::move(a_pairs), 0.0f, std::move(a_actors) });
	}

	void FluidManager::Load(RE::ActorHandle a_actor, float a_fraction)
	{
		std::scoped_lock guard(_lock);
		_pending.push_back({ Event::Type::kLoad, 0, a_actor, {}, a_fraction });
	}

	void FluidManager::EndThread(std::int32_t a_thread)
	{
		std::scoped_lock guard(_lock);
		_pending.push_back({ Event::Type::kEnd, a_thread });
	}

	void FluidManager::Scene(std::int32_t a_thread, std::vector<RE::ActorHandle> a_actors)
	{
		std::scoped_lock guard(_lock);
		_pending.push_back({ Event::Type::kScene, a_thread, {}, {}, 0.0f, std::move(a_actors) });
	}

	bool FluidManager::Inject(RE::ActorHandle a_host, std::uint32_t a_stream, RE::NiPoint3 a_point, RE::NiPoint3 a_velocity, int a_count,
		std::optional<std::array<float, 3>> a_colour, std::optional<std::array<float, 4>> a_glow)
	{
		if (!SemenEnabled() || !Settings::Get().enabled) {
			return false;
		}
		std::scoped_lock guard(_lock);
		if (_pending.size() > 4096) {
			return false;
		}
		Event event{ Event::Type::kInject, 0, a_host };
		event.stream = a_stream;
		event.point = a_point;
		event.velocity = a_velocity;
		event.count = a_count;
		event.colour = a_colour;
		event.glow = a_glow;
		_pending.push_back(std::move(event));
		return true;
	}

	std::array<float, 3> FluidManager::GiverColour(RE::Actor* a_giver, bool a_creature)
	{
		std::array<float, 3> colour = Settings::Get().Semen(a_creature).colour;
		AnatomicaBridge::CumColour(a_giver, colour);
		return colour;
	}

	void FluidManager::Snowball(RE::ActorHandle a_one, RE::ActorHandle a_other)
	{
		std::scoped_lock guard(_lock);
		if (_pending.size() > 4096) {
			return;
		}
		Event event{ Event::Type::kSnowball, 0, a_one };
		event.actors.push_back(a_other);
		_pending.push_back(std::move(event));
	}

	float FluidManager::MouthFull(RE::FormID a_actor) const
	{
		std::lock_guard lk(_mouthLock);
		const auto      it = _mouthFull.find(a_actor);
		return it != _mouthFull.end() ? it->second : 0.0f;
	}

	void FluidManager::Squeeze(RE::ActorHandle a_receiver, int a_opening)
	{
		std::scoped_lock guard(_lock);
		if (_pending.size() > 4096) {
			return;
		}
		Event event{ Event::Type::kSqueeze, 0, a_receiver };
		event.stream = static_cast<std::uint32_t>(a_opening);
		_pending.push_back(std::move(event));
	}

	void FluidManager::Held(RE::ActorHandle a_receiver, RE::ActorHandle a_giver, int a_opening, float a_particles)
	{
		if (a_particles <= 0.0f || !Settings::Get().enabled) {
			return;
		}
		std::scoped_lock guard(_lock);
		if (_pending.size() > 4096) {
			return;
		}
		Event event{ Event::Type::kHeld, 0, a_receiver };
		event.stream = static_cast<std::uint32_t>(a_opening);
		event.value = a_particles;
		event.actors = { a_giver };
		_pending.push_back(std::move(event));
	}

	std::array<float, 4> FluidManager::GiverGlow(RE::Actor* a_giver, const std::array<float, 3>& a_colour)
	{
		std::array<float, 4> glow{};
		if (a_giver && AnatomicaBridge::CumGlow(a_giver, glow)) {   // Anatomica: this man's cum glows (vampire, daedra, his race...)
			return glow;
		}
		const auto& settings = Settings::Get();
		if (!settings.semenGlow) {
			return {};
		}
		const auto& c = settings.glowCumColour ? a_colour : settings.glowColour;
		return { c[0], c[1], c[2], settings.glowStrength };
	}

	void FluidManager::Colour(Domain& a_domain, bool a_creature, const std::array<float, 3>& a_colour, const std::array<float, 4>& a_glow)
	{
		a_domain.creature = a_domain.creature || a_creature;
		if (a_domain.coloured) {
			return;
		}
		a_domain.coloured = true;
		a_domain.glow = a_glow;
		a_domain.colour = a_colour;
		a_domain.tint = TintTexture(a_colour);
		for (auto& blob : a_domain.blobs) {
			if (blob.root) {
				Tint(a_domain, blob.root.get(), blob.tint);
			}
		}
		for (auto& rope : a_domain.ropes) {
			if (rope.root) {
				Tint(a_domain, rope.root.get(), rope.tint);
			}
		}
	}

	void FluidManager::Tint(Domain& a_domain, RE::NiAVObject* a_root, std::string& a_applied)
	{
		const bool        glow = a_domain.glow[3] > 0.0f;   // 0.8.0.7
		const std::string key = glow ? a_domain.tint + "|glow" : a_domain.tint;
		if (a_domain.diagnostic || a_applied == key) {
			return;
		}
		const auto& names = MeshNames::Get();
		for (const auto& name : { names.blobShape, names.ropeShape }) {
			auto* shape = a_root->GetObjectByName(name);
			auto* geometry = shape ? shape->AsGeometry() : nullptr;
			auto* property = geometry ? geometry->GetGeometryRuntimeData().shaderProperty.get() : nullptr;
			auto* shader = property ? netimmerse_cast<RE::BSLightingShaderProperty*>(property) : nullptr;
			auto* material = shader ? static_cast<RE::BSLightingShaderMaterialBase*>(shader->material) : nullptr;
			if (!material) {
				continue;
			}
			auto* copy = static_cast<RE::BSLightingShaderMaterialBase*>(material->Create());
			if (!copy) {
				continue;
			}
			copy->CopyMembers(material);
			if (auto* textures = RE::BSShaderTextureSet::Create()) {
				for (std::uint32_t i = 0; i < RE::BSTextureSet::Texture::kTotal; ++i) {
					const auto  slot = static_cast<RE::BSTextureSet::Texture>(i);
					const char* path = material->textureSet ? material->textureSet->GetTexturePath(slot) : nullptr;
					if (path && *path) {
						textures->SetTexturePath(slot, path);
					}
				}
				textures->SetTexturePath(RE::BSTextureSet::Texture::kDiffuse,
					a_domain.tint.empty() ? "textures\\OStrands\\semen.dds" : a_domain.tint.c_str());
				copy->ClearTextures();
				copy->OnLoadTextureSet(0, textures);
			}
			shader->SetMaterial(copy, true);
			if (glow) {
				shader->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kOwnEmit, true);   // before the setup below, so the shader is built with it
			}
			shader->SetupGeometry(geometry);
			shader->FinishSetupGeometry(geometry);
			copy->~BSLightingShaderMaterialBase();
			RE::free(copy);
		}
		a_applied = key;
		Shade(a_domain, a_root);
	}

	void FluidManager::InjectNow(const Event& a_event)
	{
		const auto& settings = Settings::Get();
		const auto  host = a_event.actor.get();
		if (!host || !host->Get3D(false) || a_event.count <= 0) {
			return;
		}
		std::vector<RE::ActorHandle> hosts{ a_event.actor };
		Domain* domain = DomainFor(host.get(), a_event.point, hosts);
		if (!domain) {
			return;
		}
		{
			const auto colour = a_event.colour ? *a_event.colour : GiverColour(nullptr, false);
			Colour(*domain, false, colour, a_event.glow ? *a_event.glow : GiverGlow(nullptr, colour));
		}
		if (!domain->custom) {   // 0.8.0.6: what Anatomica lets out of him flows by its own settings
			domain->custom = true;
			domain->profile = settings.Semen(false);
			domain->profile.viscosity = settings.anatomicaOutViscosity;
			domain->stick = settings.anatomicaOutStickiness;
		}
		const std::uint64_t key = (static_cast<std::uint64_t>(a_event.actor.native_handle()) << 32) | a_event.stream;
		auto&               stream = _streams[key];
		const float         now = domain->age;
		if (a_event.stream == 0 || stream.first == 0 || now - stream.second > 0.25f) {
			stream.first = ++_nextRun;
		}
		stream.second = now;
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		auto&             particles = domain->particles;
		const std::size_t capacity = static_cast<std::size_t>(settings.fluidMaxParticles);
		const RE::NiPoint3 velocity = a_event.velocity / kUnitsPerMeter;
		for (int i = 0; i < a_event.count && particles.size() < capacity; ++i) {
			Fluid::Particle particle;
			particle.life = settings.fluidLifetime * (0.85f + 0.3f * unit(_rng));
			const RE::NiPoint3 jitter{ (unit(_rng) - 0.5f) * 0.2f, (unit(_rng) - 0.5f) * 0.2f, (unit(_rng) - 0.5f) * 0.2f };
			particle.position = ToLocal(*domain, a_event.point + jitter);
			particle.velocity = ToVec(velocity);
			particle.run = stream.first;
			if (!particles.empty() && particles.back().run == stream.first) {
				const float gap = Fluid::Length(particle.position - particles.back().position);
				if (gap < 2.0f * kSpacing) {
					particles.back().link = std::max(kDribbleSpacing * kSpacing, gap);
				}
			}
			particles.push_back(particle);
		}
		if (_streams.size() > 256) {
			std::erase_if(_streams, [&](const auto& a_entry) { return now - a_entry.second.second > 5.0f; });
		}
	}

	void FluidManager::Reset()
	{
		{
			std::scoped_lock guard(_lock);
			_pending.clear();
		}
		_emitters.clear();
		_reservoirs.clear();
		for (auto& domain : _domains) {
			Release(*domain);
		}
		_domains.clear();
		_spareBlobs.clear();
		_spareRopes.clear();
		_loads.clear();
		_streams.clear();
		_scenes.clear();
		HideShapes();
		_debugAwaitingEditor = false;
	}

	bool FluidManager::InScene(RE::ActorHandle a_actor) const
	{
		return std::ranges::any_of(_scenes, [&](const auto& a_scene) { return std::ranges::find(a_scene.second, a_actor) != a_scene.second.end(); });
	}

	bool FluidManager::SemenEnabled() const
	{
		const int mode = Settings::Get().semen;
		return mode > 0 || (mode < 0 && (_ocum || _sexlab));
	}

	bool FluidManager::SemenEnabled(std::int32_t a_thread) const
	{
		const int mode = Settings::Get().semen;
		return mode > 0 || (mode < 0 && (_ocum || SexLabBridge::Owns(a_thread)));
	}

	void FluidManager::Apply(Event& a_event)
	{
		const auto& settings = Settings::Get();
		switch (a_event.type) {
		case Event::Type::kClimax:
			StartClimax(a_event);
			break;
		case Event::Type::kScene:
			_scenes[a_event.thread] = a_event.actors;
			break;
		case Event::Type::kInject:
			InjectNow(a_event);
			break;
		case Event::Type::kSnowball: {   // 0.8.0.8: the fuller mouth gives half to the other
			if (a_event.actors.empty()) {
				break;
			}
			const RE::ActorHandle one = a_event.actor, other = a_event.actors.front();
			auto mouthOf = [&](RE::ActorHandle h) { return std::ranges::find_if(_reservoirs, [&](const Reservoir& r) { return r.actor == h && r.opening == Opening::kMouth; }); };
			auto a = mouthOf(one), b = mouthOf(other);
			const float va = a != _reservoirs.end() ? a->volume : 0.0f, vb = b != _reservoirs.end() ? b->volume : 0.0f;
			if (std::max(va, vb) < 3.0f) {
				break;
			}
			const RE::ActorHandle to = va >= vb ? other : one, from = va >= vb ? one : other;
			auto src = va >= vb ? a : b;
			const float give = src->volume * 0.5f;
			src->volume -= give;
			auto dst = mouthOf(to);
			if (dst == _reservoirs.end()) {
				Reservoir reservoir;
				std::uniform_real_distribution<float> unit(0.0f, 1.0f);
				reservoir.id = ++_nextEmitter;
				reservoir.actor = to;
				reservoir.phase = unit(_rng) * 2.0f * std::numbers::pi_v<float>;
				reservoir.period = 1.4f + unit(_rng);
				reservoir.opening = Opening::kMouth;
				reservoir.hosts = { to, from };
				_reservoirs.push_back(std::move(reservoir));
				dst = std::prev(_reservoirs.end());
			}
			dst->volume += give;
			dst->age = 0.0f;
			if (Settings::Get().debugLog) {
				logger::info("snowball: {:.0f} passed from one mouth to the other", give);
			}
			break;
		}
		case Event::Type::kSqueeze: {   // 0.8.0.8: some of what it holds is squeezed out round the shaft
			const auto opening = static_cast<Opening>(a_event.stream);
			auto it = std::ranges::find_if(_reservoirs, [&](const Reservoir& r) { return r.actor == a_event.actor && r.opening == opening; });
			if (it != _reservoirs.end() && it->volume >= 8.0f) {
				const float out = it->volume * (opening == Opening::kMouth ? 0.06f : 0.04f);
				it->gush += out;
				it->volume -= out;
			}
			break;
		}
		case Event::Type::kHeld: {   // 0.8.0.8
			const auto opening = static_cast<Opening>(a_event.stream);
			auto it = std::ranges::find_if(_reservoirs, [&](const Reservoir& r) { return r.actor == a_event.actor && r.opening == opening; });
			if (it == _reservoirs.end()) {
				Reservoir reservoir;
				std::uniform_real_distribution<float> unit(0.0f, 1.0f);
				reservoir.id = ++_nextEmitter;
				reservoir.actor = a_event.actor;
				reservoir.phase = unit(_rng) * 2.0f * std::numbers::pi_v<float>;
				reservoir.period = 1.4f + unit(_rng);
				reservoir.opening = opening;
				if (!a_event.actors.empty()) {
					reservoir.plug = a_event.actors.front();
					reservoir.hosts = a_event.actors;
				}
				_reservoirs.push_back(std::move(reservoir));
				it = std::prev(_reservoirs.end());
			}
			it->volume += a_event.value;
			it->age = 0.0f;
			break;
		}
		case Event::Type::kEnd:
			_scenes.erase(a_event.thread);
			std::erase_if(_emitters, [&](Emitter& a_emitter) {
				if (a_emitter.thread != a_event.thread) {
					return false;
				}
				if (a_emitter.pulses.empty()) {
					return true;
				}
				const float cutoff = a_emitter.clock + kAfterScene;
				const auto  first = std::min(a_emitter.pulse + 1, a_emitter.pulses.size());
				const auto  late = std::find_if(a_emitter.pulses.begin() + first, a_emitter.pulses.end(), [&](const Pulse& a_pulse) { return a_pulse.at > cutoff; });
				a_emitter.pulses.erase(late, a_emitter.pulses.end());
				return false;
			});
			break;
		case Event::Type::kLoad:
			{
				const float fraction = std::isfinite(a_event.value) ? std::max(a_event.value, 0.0f) : kTypicalLoad;
				_loads[a_event.actor.native_handle()] = { fraction, 0.0f };
				float amount = fraction < kDryLoad ? 0.0f : std::clamp(fraction / kTypicalLoad, 0.2f, 2.0f) * settings.semenAmount;
				for (auto& emitter : _emitters) {
					if (emitter.actor != a_event.actor || emitter.loaded) {
						continue;
					}
					amount = fraction < kDryLoad ? 0.0f : std::clamp(fraction / kTypicalLoad, 0.2f, 2.0f) * emitter.profile.amount;
					emitter.loaded = true;
					emitter.wait = 0.0f;
					if (emitter.pulses.empty()) {
						emitter.amount = amount;
					} else if (amount <= 0.0f) {
						emitter.pulses.resize(emitter.pulse + (emitter.emitted > 0 ? 1 : 0));
					} else {
						const float scale = amount / std::max(emitter.amount, 0.01f);
						for (std::size_t p = emitter.pulse + 1; p < emitter.pulses.size(); ++p) {
							emitter.pulses[p].particles = std::max(1, static_cast<int>(std::lround(emitter.pulses[p].particles * scale)));
						}
						emitter.amount = amount;
					}
				}
				if (settings.debugLog) {
					const auto actor = a_event.actor.get();
					logger::info("OCum load for {}: {:.0f}% of storage, amount x{:.2f}{}", actor ? actor->GetDisplayFullName() : "?",
						fraction * 100.0f, amount, amount <= 0.0f ? " (dry)" : "");
				}
			}
			break;
		}
	}

	void FluidManager::StartClimax(const Event& a_event)
	{
		const auto& settings = Settings::Get();
		if (!SemenEnabled(a_event.thread)) {
			if (settings.debugLog) {
				logger::info("semen is off; set [Semen] Enabled = true, or install OCum while it is auto");
			}
			return;
		}
		const auto actor = a_event.actor.get();
		auto*      root = actor ? actor->Get3D(false) : nullptr;
		if (!root || (!settings.creatures && !IsPerson(actor.get()) && !Colossal::BeastPerson(actor.get()))) {
			return;
		}
		const auto shaft = GetShaftState(actor.get());
		if (!shaft.schlong) {
			if (settings.debugLog) {
				logger::info("{} climaxed without a schlong; no semen", actor->GetDisplayFullName());
			}
			return;
		}
		if (shaft.strapOn) {
			if (settings.debugLog) {
				logger::info("{} climaxed wearing a strap-on; no semen", actor->GetDisplayFullName());
			}
			return;
		}
		if (std::ranges::any_of(_emitters, [&](const Emitter& e) { return e.actor == a_event.actor; })) {
			return;
		}
		Emitter emitter;
		emitter.id = ++_nextEmitter;
		emitter.thread = a_event.thread;
		emitter.actor = a_event.actor;
		emitter.hosts = a_event.actors;
		for (const auto& pair : a_event.pairs) {
			if (pair.giver == a_event.actor && IsPenis(pair.act)) {
				emitter.pair = pair;
				break;
			}
		}
		const auto receiver = emitter.pair ? emitter.pair->receiver.get() : RE::NiPointer<RE::Actor>{};
		const auto kind = Colossal::Of(actor.get(), receiver.get());
		emitter.creature = kind.colossal;
		emitter.profile = Colossal::Profile(kind);
		emitter.size = Colossal::Size(kind);
		if (kind.linked && kind.colossal) {   // 0.8.0.6: a thicker load clings more too
			emitter.stick = std::clamp(settings.semenStickiness * std::sqrt(std::max(kind.sticky, 0.01f)), Settings::kStickinessMin, Settings::kStickinessMax);
		}
		if (kind.colossal && settings.colossalCords) {   // 0.8.0.7: thick unbroken cords
			emitter.profile.cohesion = std::clamp(emitter.profile.cohesion * 1.8f, Settings::kCohesionMin, Settings::kCohesionMax);
			emitter.profile.stretch = std::clamp(emitter.profile.stretch * 1.8f, Settings::kStretchMin, Settings::kStretchMax);
			emitter.size *= 1.15f;
		}
		if (settings.furCling && receiver && Colossal::BeastForm(receiver.get()) != 0) {   // 0.8.0.8: it clings in the fur
			emitter.stick = std::clamp((emitter.stick < 0.0f ? settings.semenStickiness : emitter.stick) * 1.6f, Settings::kStickinessMin, Settings::kStickinessMax);
			emitter.profile.viscosity = std::clamp(emitter.profile.viscosity * 1.35f, Settings::kViscosityMin, Settings::kViscosityMax);
		}
		const auto& profile = emitter.profile;
		emitter.colour = profile.colour;
		if (!kind.hasColour) {
			AnatomicaBridge::CumColour(actor.get(), emitter.colour);
		}
		if (Colossal::BeastForm(actor.get()) == 3) {   // 0.8.0.8: a Vampire Lord's
			if (settings.lordBlood) {   // blood-dark
				for (int c = 0; c < 3; ++c) {
					emitter.colour[c] = emitter.colour[c] + (settings.lordBloodColour[c] - emitter.colour[c]) * settings.lordBloodMix;
				}
			}
			if (settings.lordCold) {   // cold and thin: runs freer
				emitter.profile.viscosity = std::clamp(emitter.profile.viscosity * 0.7f, Settings::kViscosityMin, Settings::kViscosityMax);
				emitter.profile.cohesion = std::clamp(emitter.profile.cohesion * 0.85f, Settings::kCohesionMin, Settings::kCohesionMax);
			}
		}
		emitter.glow = GiverGlow(actor.get(), emitter.colour);
		emitter.amount = profile.amount;
		if (settings.debugLog && kind.colossal) {
			logger::info("{}: Colossal Load ({}) - amount {:.2f}, {} spurts, strength {:.2f}, viscosity {:.0f}, drawn x{:.2f}", actor->GetDisplayFullName(),
				kind.linked ? std::format("Anatomica, {:.0f}%", kind.weight * 100.0f) : std::string("creature, More Nasty Critters"), profile.amount,
				profile.pulses, profile.strength, profile.viscosity, emitter.size);
		}
		if (auto it = _loads.find(a_event.actor.native_handle()); it != _loads.end()) {
			const float fraction = it->second.first;
			if (fraction < kDryLoad) {
				if (settings.debugLog) {
					logger::info("{} climaxed dry (OCum)", actor->GetDisplayFullName());
				}
				return;
			}
			emitter.amount = std::clamp(fraction / kTypicalLoad, 0.2f, 2.0f) * profile.amount;
			emitter.loaded = true;
		} else if (_ocum && a_event.thread == 0) {
			emitter.wait = settings.ocumWait;
		}
		// 0.8.0.8: a blowjob finish can pull out onto the face
		if (emitter.pair && emitter.pair->act == Act::kFellatio && receiver && settings.oral && settings.facialChance > 0.0f &&
			std::uniform_real_distribution<float>(0.0f, 1.0f)(_rng) < settings.facialChance) {
			emitter.facial = true;
			AnatomicaBridge::Facial(receiver.get(), actor.get(), emitter.amount);
			if (settings.debugLog) {
				logger::info("{} pulls out: a facial for {}", actor->GetDisplayFullName(), receiver->GetDisplayFullName());
			}
		}
		if (settings.debugLog) {
			logger::info("{} climaxes in thread {}: {}, amount x{:.2f}{}", actor->GetDisplayFullName(), a_event.thread,
				emitter.pair ? std::format("{} partner", ActName(emitter.pair->act)) : std::string("no penetration"), emitter.amount,
				emitter.wait > 0.0f ? std::format(", waiting up to {}s for OCum", emitter.wait) : std::string{});
		}
		_emitters.push_back(std::move(emitter));
	}

	void FluidManager::Plan(Emitter& a_emitter)
	{
		const auto&                           settings = Settings::Get();
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		auto&                                 pulses = a_emitter.pulses;
		pulses.clear();
		const float amount = a_emitter.amount;
		const auto& profile = a_emitter.profile;
		const int   count = profile.pulses;
		float     at = 0.0f;
		for (int k = 0; k < count; ++k) {
			const float progress = count > 1 ? static_cast<float>(k) / static_cast<float>(count - 1) : 0.0f;
			const float strength = std::max(0.15f, 1.0f - 0.85f * progress) * (0.85f + 0.3f * unit(_rng));
			const bool wavy = unit(_rng) < 0.6f;
			pulses.push_back({ at, (0.2f + 2.0f * strength) * profile.strength, kSlotSpacing * kSpacing,
				std::max(1, static_cast<int>(std::lround(40.0f * strength * amount))), 0.03f + 0.06f * unit(_rng),
				unit(_rng) * 2.0f * std::numbers::pi_v<float>, wavy ? 0.03f + 0.09f * unit(_rng) : 0.0f, 6.0f + 8.0f * unit(_rng) });
			at += 0.5f + 0.35f * progress + 0.15f * unit(_rng);
		}
		pulses.push_back({ at, 0.08f, kDribbleSpacing * kSpacing, std::max(1, static_cast<int>(std::lround(8.0f * amount))), 0.1f, 0.0f });
		a_emitter.planned = 0;
		for (const auto& pulse : pulses) {
			a_emitter.planned += pulse.particles;
		}
	}

	bool FluidManager::Step(Emitter& a_emitter, float a_delta)
	{
		const auto& settings = Settings::Get();
		if (a_emitter.wait > 0.0f) {
			a_emitter.wait -= a_delta;
			if (a_emitter.wait > 0.0f) {
				return true;
			}
		}
		if (a_emitter.pulses.empty()) {
			if (a_emitter.amount <= 0.0f) {
				return false;
			}
			Plan(a_emitter);
		}
		const auto actor = a_emitter.actor.get();

		std::vector<Point> rim;
		RE::NiPoint3       center;
		RE::NiPoint3       inward;
		RE::NiPoint3       axis;
		RE::NiPoint3       nozzle;
		bool               inside = false;
		std::vector<RE::ActorHandle> hosts = a_emitter.hosts;
		if (std::ranges::find(hosts, a_emitter.actor) == hosts.end()) {
			hosts.push_back(a_emitter.actor);
		}
		const auto tip = Body::TipOf(actor.get());
		if (!tip) {
			return false;
		}
		axis = tip->axis;
		const RE::NiPoint3 end = tip->point;
		nozzle = end + axis * kNozzleOffset;
		if (a_emitter.pair) {
			if (std::ranges::find(hosts, a_emitter.pair->receiver) == hosts.end()) {
				hosts.push_back(a_emitter.pair->receiver);
			}
			const auto receiver = a_emitter.pair->receiver.get();
			auto*      receiver3D = receiver ? receiver->Get3D(false) : nullptr;
			if (receiver3D && !FindOpening(receiver3D, OpeningOf(a_emitter.pair->act), rim, center, inward)) {
				inside = (end - center).Dot(inward) > 0.0f;
				// 0.8.0.6: once a finish is going into an Anatomica anus, keep it in him while the tip stays close
				if (settings.anatomicaHold && EffectiveOpening(receiver3D, OpeningOf(a_emitter.pair->act)) == Opening::kAnus &&
					AnatomicaBridge::TakesOver(receiver.get())) {
					if (inside) {
						a_emitter.heldIn = true;
					} else if (a_emitter.heldIn && end.GetDistance(center) < 12.0f * receiver3D->world.scale) {
						inside = true;
					}
				}
			}
		}
		// 0.8.0.9g: a facial only once he has really pulled out - a scene that keeps the tip deep in his mouth (a face-fuck
		// that never pulls back) had the load start in front of his face and land on his chin; it now stays a mouth finish,
		// and what does not fit comes out round his lips
		if (a_emitter.facial && inside) {
			a_emitter.facial = false;
			if (settings.debugLog) {
				logger::info("still deep in the mouth: no facial - it fills the mouth instead");
			}
		}
		if (a_emitter.facial && a_emitter.pair) {   // 0.8.0.8: from just in front of the face, at it
			const auto receiver = a_emitter.pair->receiver.get();
			auto*      receiver3D = receiver ? receiver->Get3D(false) : nullptr;
			std::vector<Point> lips;
			RE::NiPoint3       mouth, forward;
			if (receiver3D && MouthSite(receiver3D, lips, mouth, forward)) {
				const float  scale = receiver3D->world.scale;
				RE::NiPoint3 up{ 0.0f, 0.0f, 1.0f };
				if (auto* head = receiver3D->GetObjectByName(Names::Get().head)) {
					up = head->world.rotate * RE::NiPoint3{ 0.0f, 0.0f, 1.0f };
				}
				nozzle = mouth + forward * (7.0f * scale) - up * (1.5f * scale);
				axis = -forward + up * 0.35f;
				axis.Unitize();
				inside = false;
			}
		}
		if (a_emitter.hasNozzle && a_delta > 0.0f) {
			RE::NiPoint3 measured = (nozzle - a_emitter.lastNozzle) / (a_delta * kUnitsPerMeter);
			if (const float speed = measured.Length(); speed > kMaxNozzleSpeed) {
				measured = measured * (kMaxNozzleSpeed / speed);
			}
			const float blend = 1.0f - std::exp(-a_delta / kCarrySmoothing);
			a_emitter.carried = a_emitter.carried + (measured - a_emitter.carried) * blend;
		}
		const RE::NiPoint3 carried = a_emitter.carried * kCarry;
		a_emitter.lastNozzle = nozzle;
		a_emitter.hasNozzle = true;
		if (inside != a_emitter.inside && settings.debugLog) {
			logger::info("{} is now {} the opening", actor->GetDisplayFullName(), inside ? "inside" : "outside");
		}
		a_emitter.inside = inside;
		a_emitter.clock += a_delta;

		Domain* domain = FindDomain(a_emitter.domain);
		if (domain && !Holds(*domain, actor.get(), nozzle)) {
			domain = nullptr;
		}
		if (!domain) {
			domain = DomainFor(actor.get(), nozzle, hosts);
			if (!domain) {
				return false;
			}
			a_emitter.domain = domain->id;
		}
		Colour(*domain, a_emitter.creature, a_emitter.colour, a_emitter.glow);
		if (!domain->custom) {
			domain->custom = true;
			domain->profile = a_emitter.profile;
			domain->size = a_emitter.size;
			domain->stick = a_emitter.stick;
		}
		if (a_emitter.pair) {
			const std::pair opening{ a_emitter.pair->receiver, OpeningOf(a_emitter.pair->act) };
			if (std::ranges::find(domain->openings, opening) == domain->openings.end()) {
				domain->openings.push_back(opening);
			}
		}

		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		const RE::NiPoint3                    side = Normalized(axis.Cross({ 0.0f, 0.0f, 1.0f }), { 1.0f, 0.0f, 0.0f });
		const RE::NiPoint3                    lift = side.Cross(axis);
		auto&                                 particles = domain->particles;
		const std::size_t                     capacity = static_cast<std::size_t>(settings.fluidMaxParticles);
		const auto                            source = [&]() {
			if (!a_emitter.oozing || rim.empty()) {
				return std::pair{ nozzle, axis };
			}
			return std::pair{ center - inward * kExitDepth, -inward };
		};

		const float                now = a_emitter.clock - domain->accumulator;
		std::optional<std::size_t> newest;
		while (a_emitter.pulse < a_emitter.pulses.size()) {
			const Pulse& pulse = a_emitter.pulses[a_emitter.pulse];
			if (now < pulse.at) {
				break;
			}
			if (a_emitter.emitted == 0 && a_emitter.slot <= 0.0f) {
				a_emitter.run = ++_nextRun;
				a_emitter.oozing = inside && !rim.empty();
				const float overflow = a_emitter.heldIn ? settings.anatomicaOverflow : settings.semenOverflow;   // 0.8.0.6
				a_emitter.count = a_emitter.oozing ? std::max(1, static_cast<int>(std::lround(pulse.particles * overflow))) :
				                                     pulse.particles;
				if (a_emitter.oozing && a_emitter.pair && OpeningOf(a_emitter.pair->act) == Opening::kMouth) {
					// 0.8.0.9k: a finish in the mouth is put IN the mouth - nothing is fired out from inside it any more (drops born
					// round the shaft were caught by it and thrown out of the mouth, up into the air). Some is swallowed, the mouth
					// holds the rest; whatever doesn't fit pours out over the lips as a spill (Deposit, Leak)
					a_emitter.count = 0;
				}
				if (a_emitter.oozing) {
					Deposit(a_emitter, static_cast<float>(pulse.particles - a_emitter.count));   // (a full mouth's spill wells out round the lips - Leak)
					// 0.8.0.8: a finish in the mouth can come out of the nose too (more likely deep in the throat)
					if (!a_emitter.noseRolled && a_emitter.pair && OpeningOf(a_emitter.pair->act) == Opening::kMouth && settings.noseChance > 0.0f) {
						a_emitter.noseRolled = true;
						const bool deep = (end - center).Dot(inward) > 4.0f;
						if (unit(_rng) < settings.noseChance + (deep ? settings.noseDeep : 0.0f)) {
							const RE::NiPoint3 outward = -inward;
							const RE::NiPoint3 sideN = Normalized(outward.Cross({ 0.0f, 0.0f, 1.0f }), { 1.0f, 0.0f, 0.0f });
							const RE::NiPoint3 upN = sideN.Cross(outward);
							const int          n = std::max(2, static_cast<int>(std::lround(6.0f * settings.noseAmount * (a_emitter.creature ? 2.0f : 1.0f))));
							for (float s : { 0.35f, -0.35f }) {
								Inject(a_emitter.pair->receiver, 0, center + upN * 2.3f + outward * 0.9f + sideN * s, outward * 2.5f + RE::NiPoint3{ 0.0f, 0.0f, -2.0f }, n, std::nullopt);
							}
							if (settings.debugLog) {
								logger::info("a mouth finish comes out of the nose{}", deep ? " (deep in the throat)" : "");
							}
						}
					}
				} else if (!inside) {   // 0.8.0.8: where this spurt lands outside a body (stains on clothes, splashes)
					Stains::Spurt(actor.get(), nozzle, Normalized(axis, { 0.0f, 0.0f, -1.0f }), pulse.speed, a_emitter.colour,
						static_cast<float>(pulse.particles) / 40.0f * a_emitter.size);
				}
			}
			const auto [origin, outlet] = source();
			const bool         oozing = a_emitter.oozing && !rim.empty();
			const float        spacing = oozing ? kDribbleSpacing * kSpacing : pulse.spacing;
			const float        elapsed = now - pulse.at;
			const float        tilt = oozing ? 0.0f : std::tan(pulse.spread);
			RE::NiPoint3 aim = Normalized(outlet + (side * std::cos(pulse.angle) + lift * std::sin(pulse.angle)) * tilt, outlet);
			// 0.8.0.9j: a spurt into the open air never goes up much (a man kneeling with it pointing up sprayed it at the
			// ceiling, to rain down): at most ~20 degrees above level, and the steeper it pointed, the softer it comes out
			float rise = 1.0f;
			if (!oozing && aim.z > kMaxRise) {
				RE::NiPoint3 flat{ aim.x, aim.y, 0.0f };
				const float  fl = flat.Length();
				flat = fl > 1e-4f ? flat / fl : Normalized(RE::NiPoint3{ side.x, side.y, 0.0f }, { 1.0f, 0.0f, 0.0f });
				rise = std::clamp(1.0f - (aim.z - kMaxRise), 0.4f, 1.0f);
				aim = Normalized(flat * std::sqrt(1.0f - kMaxRise * kMaxRise) + RE::NiPoint3{ 0.0f, 0.0f, kMaxRise }, flat);
			}
			while (a_emitter.emitted < a_emitter.count && a_emitter.slot <= elapsed) {
				const float speed = oozing ? kOozeSpeed : rise * pulse.speed * Taper(static_cast<float>(a_emitter.emitted) / static_cast<float>(a_emitter.count));
				const float age = elapsed - a_emitter.slot;
				a_emitter.slot += spacing / std::max(speed, 0.02f);
				++a_emitter.emitted;
				if (particles.size() >= capacity) {
					continue;
				}
				const float        sway = oozing ? 0.0f : pulse.wave * std::sin(2.0f * std::numbers::pi_v<float> * pulse.frequency * (a_emitter.slot - age));
				const RE::NiPoint3 bend = (lift * std::cos(pulse.angle) - side * std::sin(pulse.angle)) * sway;
				const RE::NiPoint3 wobble = (side * (unit(_rng) - 0.5f) + lift * (unit(_rng) - 0.5f)) * (oozing ? 0.3f : 0.03f);
				const RE::NiPoint3 direction = Normalized(aim + bend + wobble, aim);
				const RE::NiPoint3 velocity = direction * speed + carried * (oozing ? 0.5f : 1.0f);
				const float        turn = unit(_rng) * 2.0f * std::numbers::pi_v<float>;
				const RE::NiPoint3 disc = oozing ? (side * std::cos(turn) + lift * std::sin(turn)) * (kGlobDisc * kSpacing * kUnitsPerMeter * std::sqrt(unit(_rng))) :
				                                   RE::NiPoint3{};
				Fluid::Particle    particle;
				particle.life = settings.fluidLifetime * (0.85f + 0.3f * unit(_rng));
				particle.position = ToLocal(*domain, origin + disc + velocity * (age * kUnitsPerMeter));
				particle.velocity = ToVec(velocity);
				particle.run = a_emitter.run;
				if (!particles.empty() && particles.back().run == a_emitter.run) {
					const float gap = Fluid::Length(particle.position - particles.back().position);
					if (gap < 2.0f * kSpacing) {
						particles.back().link = std::max(spacing, gap);
					}
				}
				newest = particles.size();
				particles.push_back(particle);
			}
			if (a_emitter.emitted < a_emitter.count) {
				break;
			}
			++a_emitter.pulse;
			a_emitter.emitted = 0;
			a_emitter.slot = 0.0f;
		}
		const Fluid::Vec3 hold = ToLocal(*domain, source().first);
		const auto        held = std::ranges::find_if(domain->anchors, [&](const Fluid::Anchor& a) { return a.owner == a_emitter.id; });
		if (newest) {
			const float rest = std::max(Fluid::Length(particles[*newest].position - hold), 0.5f * kSpacing);
			if (held != domain->anchors.end()) {
				*held = { *newest, hold, rest, a_emitter.id };
			} else {
				domain->anchors.push_back({ *newest, hold, rest, a_emitter.id });
			}
		} else if (held != domain->anchors.end()) {
			held->point = hold;
		}
		if (a_emitter.pulse < a_emitter.pulses.size()) {
			return true;
		}
		a_emitter.hang += a_delta;
		const bool holding = std::ranges::any_of(domain->anchors, [&](const Fluid::Anchor& a) { return a.owner == a_emitter.id; });
		if (holding && a_emitter.hang < kHangTime) {
			return true;
		}
		std::erase_if(domain->anchors, [&](const Fluid::Anchor& a) { return a.owner == a_emitter.id; });
		return false;
	}

	float FluidManager::Deposit(const Emitter& a_emitter, float a_particles)
	{
		if (!a_emitter.pair || a_particles <= 0.0f) {
			return 0.0f;
		}
		const Opening opening = OpeningOf(a_emitter.pair->act);
		if (const auto receiver = a_emitter.pair->receiver.get(); receiver && opening != Opening::kMouth) {
			auto* root = receiver->Get3D(false);
			if (root && EffectiveOpening(root, opening) == Opening::kAnus && AnatomicaBridge::TakesOver(receiver.get())) {
				const float share = a_particles / static_cast<float>(std::max(a_emitter.planned, 1));
				const float scale = a_emitter.amount / std::max(Settings::Get().Semen(false).amount, 0.01f);   // 0.8.0.5: in normal loads (a Colossal Load counts as several)
				const auto  giver = a_emitter.actor.get();
				AnatomicaBridge::SemenIn(receiver.get(), giver.get(), share * scale, a_emitter.colour);
				if (Settings::Get().debugLog) {
					logger::info("{} keeps {:.0f} particles ({:.2f} of a load) for Anatomica", receiver->GetDisplayFullName(), a_particles, share * scale);
				}
				return 0.0f;
			}
		}
		if (opening == Opening::kMouth) {   // 0.8.0.8: some is swallowed, the rest is held in the mouth
			const float swallowed = a_particles * std::clamp(Settings::Get().swallow, 0.0f, 1.0f);
			if (swallowed > 0.0f) {   // Anatomica makes a gulp
				const float scale = a_emitter.amount / std::max(Settings::Get().Semen(false).amount, 0.01f);
				const auto  receiver = a_emitter.pair->receiver.get();
				const auto  giver = a_emitter.actor.get();
				AnatomicaBridge::Swallow(receiver.get(), giver.get(), swallowed / static_cast<float>(std::max(a_emitter.planned, 1)) * scale);
			}
			a_particles -= swallowed;
			if (a_particles < 1.0f) {
				return 0.0f;
			}
		}
		auto          it = std::ranges::find_if(_reservoirs, [&](const Reservoir& r) {
			return r.actor == a_emitter.pair->receiver && r.opening == opening;
		});
		if (it == _reservoirs.end()) {
			Reservoir reservoir;
			std::uniform_real_distribution<float> unit(0.0f, 1.0f);
			reservoir.id = ++_nextEmitter;
			reservoir.actor = a_emitter.pair->receiver;
			reservoir.phase = unit(_rng) * 2.0f * std::numbers::pi_v<float>;
			reservoir.period = 1.4f + unit(_rng);
			reservoir.opening = opening;
			_reservoirs.push_back(std::move(reservoir));
			it = std::prev(_reservoirs.end());
		}
		it->plug = a_emitter.actor;
		it->hosts = a_emitter.hosts;
		it->volume += a_particles;
		it->plugged = true;
		it->age = 0.0f;
		float spilled = 0.0f;
		if (opening == Opening::kMouth) {
			// 0.8.0.9k: a mouth only holds so much: some of each spurt pours straight back out (MouthSpray, a Colossal Load
			// more), and in a scene whatever is past what it holds spills out over his lips at once - a pool running off his
			// lips and chin, not jets
			const auto& settings = Settings::Get();
			float out = a_particles * std::min(settings.mouthSpray * (a_emitter.creature ? 1.5f : 1.0f), 0.9f);
			if (InScene(it->actor) && it->volume - out > settings.mouthHold) {
				out = it->volume - settings.mouthHold;
			}
			out = std::clamp(out, 0.0f, it->volume);
			if (out >= 1.0f) {
				it->volume -= out;
				it->gush += out;   // 0.8.0.9l: it wells out all round his lips (Leak), a moment after the spurt
				if (settings.debugLog) {
					const auto receiver = it->actor.get();
					logger::info("{}'s mouth spills {:.0f} over the lips; {:.0f} held", receiver ? receiver->GetDisplayFullName() : "?", out, it->volume);
				}
				spilled = out;
			}
		}
		return spilled;
	}

	bool FluidManager::Leak(Reservoir& a_reservoir, float a_delta)
	{
		const auto& settings = Settings::Get();
		a_reservoir.age += a_delta;
		const auto actor = a_reservoir.actor.get();
		auto*      root = actor ? actor->Get3D(false) : nullptr;
		const bool holding = std::ranges::any_of(_domains, [&](const auto& d) {
			return std::ranges::any_of(d->anchors, [&](const Fluid::Anchor& a) { return a.owner == a_reservoir.id; });
		});
		const bool empty = a_reservoir.volume < 0.5f && a_reservoir.gush < 0.5f;
		const bool mouth = a_reservoir.opening == Opening::kMouth;   // 0.8.0.8
		const bool dressed = !mouth && root && !Revealing::Exposed(actor.get());   // (clothes do not cover a mouth)
		if (dressed) {
			if (a_reservoir.dressed <= 0.0f && settings.debugLog) {
				logger::info("{} is dressed; their {} spills for {}s more", actor->GetDisplayFullName(), OpeningName(a_reservoir.opening), kDressedGrace);
			}
			a_reservoir.dressed += a_delta;
		}
		if (!root || a_reservoir.dressed > kDressedGrace || a_reservoir.age > kReservoirLife * (mouth ? 3.0f : 1.0f) || (empty && !holding)) {
			if (settings.debugLog && actor) {
				logger::info("{}'s {} stops leaking with {:.0f} left", actor->GetDisplayFullName(), OpeningName(a_reservoir.opening), a_reservoir.volume);
			}
			return false;
		}
		std::vector<Point> rim;
		RE::NiPoint3       center;
		RE::NiPoint3       inward;
		if (FindOpening(root, a_reservoir.opening, rim, center, inward)) {
			return false;
		}
		const RE::NiPoint3 outward = -inward;
		RE::NiPoint3       exit = center + outward * kExitDepth;
		if (mouth && rim.size() >= 4) {   // 0.8.0.8: it dribbles out of a corner of the mouth (they take turns) - 0.8.0.9k: a spill too (from
		                                  // the middle it was born on the shaft, which threw it)
			// 0.8.0.9: just outside the corner (out from his lips and a little to that side), so it drips off the corner and
			// falls instead of running down the skin to the middle of his chin and pouring off there
			// 0.8.0.9l: from the lower corner (they took turns - with his head tipped it ran uphill out of the higher one); about
			// level, it stays with the one it was using
			{
				const float zr = rim[2].World().z, zl = rim[3].World().z;
				if (std::abs(zr - zl) > 0.3f) {
					a_reservoir.side = zr < zl ? 0u : 1u;
				}
			}
			const RE::NiPoint3 corner = rim[2 + (a_reservoir.side & 1u)].World();
			RE::NiPoint3       aside = corner - center;
			aside -= outward * aside.Dot(outward);
			const float        span = aside.Length();
			aside = span > 1e-4f ? aside / span : RE::NiPoint3{};
			exit = corner + outward * 0.45f + aside * 0.25f;
		}
		const auto         plug = a_reservoir.plug.get();
		const bool         plugged = !dressed && TipInside(plug.get(), center, inward);
		if (!a_reservoir.plugged && plugged && a_reservoir.volume >= 10.0f) {   // 0.8.0.8: going in again pushes some out round the shaft
			const float out = a_reservoir.volume * 0.2f;
			a_reservoir.gush += out;
			a_reservoir.volume -= out;
		}
		if (a_reservoir.plugged && !plugged && a_reservoir.volume >= 1.0f) {
			auto* plug3D = plug ? plug->Get3D(false) : nullptr;
			const bool knot = settings.knotHold && plug3D && (plug3D->GetObjectByName(RE::BSFixedString("WWLK 1")) || plug3D->GetObjectByName(RE::BSFixedString("WWRK 1")));
			const float gush = a_reservoir.volume * (knot ? std::min(kGushShare * 2.5f, 0.85f) : kGushShare);   // 0.8.0.8: the knot held it all in
			a_reservoir.gush += gush;
			a_reservoir.volume -= gush;
			if (settings.debugLog) {
				logger::info("{} pulls out of {}'s {}: {:.0f} gush out, {:.0f} still inside", plug ? plug->GetDisplayFullName() : "?",
					actor->GetDisplayFullName(), OpeningName(a_reservoir.opening), gush, a_reservoir.volume);
			}
		}
		a_reservoir.plugged = plugged;

		std::vector<RE::ActorHandle> hosts = a_reservoir.hosts;
		if (std::ranges::find(hosts, a_reservoir.actor) == hosts.end()) {
			hosts.push_back(a_reservoir.actor);
		}
		Domain* domain = FindDomain(a_reservoir.domain);
		if (domain && !Holds(*domain, actor.get(), exit)) {
			domain = nullptr;
		}
		if (!domain) {
			domain = DomainFor(actor.get(), exit, hosts);
			if (!domain) {
				return false;
			}
			a_reservoir.domain = domain->id;
		}
		if (plug && (!domain->coloured || !domain->custom)) {
			const auto kind = Colossal::Of(plug.get(), actor.get());
			const auto profile = Colossal::Profile(kind);
			auto       colour = profile.colour;
			if (!kind.hasColour) {
				AnatomicaBridge::CumColour(plug.get(), colour);
			}
			Colour(*domain, kind.colossal, colour, GiverGlow(plug.get(), colour));
			if (!domain->custom) {
				domain->custom = true;
				domain->profile = profile;
				domain->size = Colossal::Size(kind);
			}
		}
		const std::pair opening{ a_reservoir.actor, a_reservoir.opening };
		if (std::ranges::find(domain->openings, opening) == domain->openings.end()) {
			domain->openings.push_back(opening);
		}

		const float facing = std::clamp(0.5f - outward.z, 0.05f, 1.0f);
		const float wave = std::max(0.0f, std::sin(2.0f * std::numbers::pi_v<float> * a_reservoir.age / a_reservoir.period + a_reservoir.phase));
		const float pulse = 0.25f + 1.5f * wave * wave;
		float       rate = (plugged ? a_reservoir.volume * kSeep : a_reservoir.volume * kLeak * facing) * pulse;
		if (mouth) {
			// 0.8.0.8: once the scene is over he swallows most of what is left; only a few small dribbles get out
			if (!a_reservoir.swallowedAfter && !InScene(a_reservoir.actor) && a_reservoir.volume + a_reservoir.gush > 4.0f) {
				a_reservoir.swallowedAfter = true;
				const float gone = a_reservoir.volume * 0.75f + a_reservoir.gush * 0.6f;
				a_reservoir.volume *= 0.25f;
				a_reservoir.gush *= 0.4f;
				AnatomicaBridge::Swallow(actor.get(), nullptr, 0.3f);   // a gulp or two (Anatomica)
				if (settings.debugLog) {
					logger::info("{} swallows {:.0f} after the scene; {:.0f} left to dribble", actor->GetDisplayFullName(), gone, a_reservoir.volume + a_reservoir.gush);
				}
			}
			// 0.8.0.9i: DeepFit says what his mouth is doing - a swallow takes some of it down, a gag pushes some out round
			// his lips, and lips sealed on the shaft let little out while he is on it
			if (DeepFitBridge::Mouth dm; DeepFitBridge::MouthOf(actor.get(), dm)) {
				if (dm.sinceGulp < a_reservoir.dfGulp && dm.sinceGulp < 0.5f && a_reservoir.volume >= 2.0f) {
					const float gone = a_reservoir.volume * 0.5f;
					a_reservoir.volume -= gone;
					if (settings.debugLog) {
						logger::info("{} swallows {:.0f} (DeepFit); {:.0f} left in the mouth", actor->GetDisplayFullName(), gone, a_reservoir.volume);
					}
				}
				if (dm.sinceGag < a_reservoir.dfGag && dm.sinceGag < 0.5f && a_reservoir.volume >= 4.0f) {
					const float out = a_reservoir.volume * 0.3f;
					a_reservoir.gush += out;
					a_reservoir.volume -= out;
					if (settings.debugLog) {
						logger::info("{} gags {:.0f} out round the shaft (DeepFit)", actor->GetDisplayFullName(), out);
					}
				}
				a_reservoir.dfGulp = dm.sinceGulp;
				a_reservoir.dfGag = dm.sinceGag;
				if (dm.in && dm.seal >= 0.0f) {
					rate *= 1.0f - 0.85f * dm.seal;
				}
				// 0.8.0.9l: the thrusts - each push in squeezes a surge out round his lips; a pull-out drags a sheet of it out
				// along the shaft
				if (dm.in && a_reservoir.lastDepth > -1e8f && a_delta > 0.0f && InScene(a_reservoir.actor)) {
					const float speed = (dm.depth - a_reservoir.lastDepth) / a_delta;   // (units a second, + = in)
					if (speed > 4.0f && a_reservoir.volume > settings.mouthHold * 0.4f) {
						const float out = a_reservoir.volume * std::clamp(speed * a_delta * 0.02f, 0.0f, 0.12f);
						a_reservoir.volume -= out;
						a_reservoir.gush += out;
					} else if (speed < -4.0f && a_reservoir.volume + a_reservoir.gush > 5.0f) {
						a_reservoir.dragUntil = a_reservoir.age + 0.35f;
						const float out = a_reservoir.volume * std::clamp(-speed * a_delta * 0.015f, 0.0f, 0.08f);
						a_reservoir.volume -= out;
						a_reservoir.gush += out;
					}
				}
				a_reservoir.lastDepth = dm.in ? dm.depth : -1e9f;
				// a mouth holding more than it can keeps welling out round his lips while it stays that full
				if (InScene(a_reservoir.actor) && a_reservoir.volume > settings.mouthHold) {
					const float out = (a_reservoir.volume - settings.mouthHold) * std::min(1.0f, 1.5f * a_delta);
					a_reservoir.volume -= out;
					a_reservoir.gush += out;
				}
			}
			{   // 0.8.0.9l: how full it is, for strings on the pull-out and DeepFit's cheeks
				const float full = std::clamp((a_reservoir.volume + a_reservoir.gush) / std::max(settings.mouthHold, 1.0f), 0.0f, 1.5f);
				{
					std::lock_guard lk(_mouthLock);
					_mouthFull[actor->GetFormID()] = full;
				}
				DeepFitBridge::SetMouthFull(actor.get(), InScene(a_reservoir.actor) ? full : full * 0.5f);
			}
			rate *= settings.dribble;
			std::uniform_real_distribution<float> roll(0.0f, 1.0f);
			if (!plugged && settings.cough > 0.0f && a_reservoir.volume >= 40.0f && roll(_rng) < settings.cough * a_delta) {   // a cough
				const float out = a_reservoir.volume * 0.45f;
				a_reservoir.gush += out;
				a_reservoir.volume -= out;
				if (settings.debugLog) {
					logger::info("{} coughs {:.0f} out of their mouth", actor->GetDisplayFullName(), out);
				}
			}
			if (settings.noseDrip && !plugged && a_reservoir.volume >= 60.0f && roll(_rng) < 0.05f * a_delta) {   // from the nose
				const RE::NiPoint3 sideN = Normalized(outward.Cross({ 0.0f, 0.0f, 1.0f }), { 1.0f, 0.0f, 0.0f });
				const RE::NiPoint3 upN = sideN.Cross(outward);
				const RE::NiPoint3 nose = center + upN * 2.3f + outward * 0.9f + sideN * (roll(_rng) < 0.5f ? 0.35f : -0.35f);
				Inject(a_reservoir.actor, 0, nose, outward * 2.0f + RE::NiPoint3{ 0.0f, 0.0f, -3.0f }, 3, std::nullopt);
				a_reservoir.volume -= 3.0f;
			}
		}
		const bool ring = mouth && rim.size() >= 4 && a_reservoir.gush >= 1.0f;   // 0.8.0.9l: an overflow - out all round his lips
		if (ring) {
			rate += kGushRate * 2.5f;   // (round the shaft too - it is pushed out past it, plugged or not)
		} else if (!plugged && a_reservoir.gush > 0.0f) {
			rate += kGushRate * std::max(facing, 0.3f);
		}
		RE::NiPoint3 carried;
		if (a_reservoir.hasExit && a_delta > 0.0f) {
			carried = (exit - a_reservoir.lastExit) / (a_delta * kUnitsPerMeter);
			if (const float speed = carried.Length(); speed > kMaxNozzleSpeed) {
				carried = carried * (kMaxNozzleSpeed / speed);
			}
		}
		a_reservoir.lastExit = exit;
		a_reservoir.hasExit = true;
		a_reservoir.release += rate * a_delta;

		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		const RE::NiPoint3                    side = Normalized(outward.Cross({ 0.0f, 0.0f, 1.0f }), { 1.0f, 0.0f, 0.0f });
		const RE::NiPoint3                    lift = side.Cross(outward);
		auto&                                 particles = domain->particles;
		const std::size_t                     capacity = static_cast<std::size_t>(settings.fluidMaxParticles);
		const Fluid::Vec3                     hold = ToLocal(*domain, exit);
		std::optional<std::size_t>            newest;
		while (a_reservoir.release >= 1.0f && (a_reservoir.volume >= 1.0f || a_reservoir.gush >= 1.0f)) {
			a_reservoir.release -= 1.0f;
			if (a_reservoir.gush >= 1.0f) {
				a_reservoir.gush -= 1.0f;
			} else {
				a_reservoir.volume -= 1.0f;
			}
			if (particles.size() >= capacity) {
				continue;
			}
			if (a_reservoir.glob <= 0) {
				a_reservoir.run = ++_nextRun;
				// (0.8.0.9l: no longer swaps corners by chance - the lower one, see above)
				a_reservoir.glob = mouth && a_reservoir.swallowedAfter ? std::uniform_int_distribution<int>(3, 9)(_rng) :   // 0.8.0.8: small dribbles
				                                                         std::uniform_int_distribution<int>(kGlobMin, kGlobMax)(_rng);
				if (mouth && a_reservoir.gush < 1.0f) {
					domain->mouthRuns[a_reservoir.run] = { a_reservoir.actor, domain->age };
				}
				a_reservoir.globSpeed = 0.5f + 0.8f * unit(_rng);
			}
			--a_reservoir.glob;
			const RE::NiPoint3 wobble = (side * (unit(_rng) - 0.5f) + lift * (unit(_rng) - 0.5f)) * 0.4f;
			RE::NiPoint3 velocity = Normalized(outward + wobble, outward) * (kLeakSpeed * a_reservoir.globSpeed) + carried * 0.5f;
			if (mouth && a_reservoir.gush < 1.0f) {   // 0.8.0.8: a slow dribble that runs down the chin
				velocity = Normalized(outward * 0.6f + RE::NiPoint3{ 0.0f, 0.0f, -1.0f } + wobble * 0.3f, outward) * (kLeakSpeed * 0.45f) + carried * 0.5f;   // 0.8.0.9: clear of his chin
			}
			RE::NiPoint3 from = exit;
			if (ring) {
				// 0.8.0.9l: an overflow wells out anywhere round the line where his lips close on the shaft - each run from its
				// own place on it, most from the lowest part (it runs down), just on his lips (never on the shaft), sliding out
				// over them and down; a pull-out drags it out along the shaft
				if (a_reservoir.glob == 0 || a_reservoir.ringAt == 0.0f) {
					// where it runs out: round the lowest part of his lips, whichever way his head is - it follows gravity, so
					// with his head tipped it pours from the lower corner or lip, and moves round smoothly as he turns
					constexpr float kTau = 2.0f * std::numbers::pi_v<float>;
					float best = 0.0f, bestZ = 1e9f;
					for (int k = 0; k < 24; ++k) {
						const float th = kTau * static_cast<float>(k) / 24.0f;
						const float z = RingPoint(rim, th).z;
						if (z < bestZ) {
							bestZ = z;
							best = th;
						}
					}
					if (a_reservoir.ringLow < 0.0f) {
						a_reservoir.ringLow = best;
					} else {
						float d = std::remainder(best - a_reservoir.ringLow, kTau);
						// (two places almost as low: stay where it is - no flicking between his lips)
						if (std::abs(RingPoint(rim, a_reservoir.ringLow).z - bestZ) < 0.25f) {
							d = 0.0f;
						}
						a_reservoir.ringLow = std::fmod(a_reservoir.ringLow + d * 0.35f + kTau, kTau);
					}
					// most runs within ~25 degrees of the lowest place, a few further round (a full mouth spills wide)
					const float g = (unit(_rng) + unit(_rng) + unit(_rng) - 1.5f) * 0.55f;
					const float wide = unit(_rng) < 0.12f ? (unit(_rng) - 0.5f) * 2.4f : 0.0f;
					a_reservoir.ringAt = std::fmod(a_reservoir.ringLow + g + wide + 2.0f * kTau, kTau) + 1e-3f;
				}
				const RE::NiPoint3 lip = RingPoint(rim, a_reservoir.ringAt + (unit(_rng) - 0.5f) * 0.12f);
				const RE::NiPoint3 mid = RingPoint(rim, -1.0f);
				RE::NiPoint3       radial = lip - mid;
				radial -= outward * radial.Dot(outward);
				radial = Normalized(radial, { 0.0f, 0.0f, -1.0f });
				from = lip + radial * (0.25f + 0.15f * unit(_rng)) + outward * 0.35f;
				velocity = radial * (0.08f + 0.08f * unit(_rng)) + outward * 0.06f + RE::NiPoint3{ 0.0f, 0.0f, -0.1f };
				if (a_reservoir.age < a_reservoir.dragUntil) {
					velocity += outward * 0.45f;   // dragged out with the shaft
				}
				velocity.z = std::min(velocity.z, 0.0f);
			}
			const float        turn = unit(_rng) * 2.0f * std::numbers::pi_v<float>;
			const RE::NiPoint3 disc = (side * std::cos(turn) + lift * std::sin(turn)) * (kGlobDisc * kSpacing * kUnitsPerMeter * std::sqrt(unit(_rng)) * (ring ? 0.4f : 1.0f));
			Fluid::Particle    particle;
			particle.life = settings.fluidLifetime * (0.85f + 0.3f * unit(_rng));
			particle.position = ToLocal(*domain, from + disc + velocity * (unit(_rng) * a_delta * kUnitsPerMeter));
			particle.velocity = ToVec(velocity);
			particle.run = a_reservoir.run;
			if (!particles.empty() && particles.back().run == a_reservoir.run) {
				const float gap = Fluid::Length(particle.position - particles.back().position);
				if (gap < 2.0f * kSpacing) {
					particles.back().link = std::max(kDribbleSpacing * kSpacing, gap);
				}
			}
			newest = particles.size();
			particles.push_back(particle);
		}
		if (a_reservoir.volume < 1.0f && a_reservoir.gush < 1.0f) {
			a_reservoir.release = 0.0f;
		}
		const auto held = std::ranges::find_if(domain->anchors, [&](const Fluid::Anchor& a) { return a.owner == a_reservoir.id; });
		if (newest) {
			const float rest = std::max(Fluid::Length(particles[*newest].position - hold), 0.5f * kSpacing);
			if (held != domain->anchors.end()) {
				*held = { *newest, hold, rest, a_reservoir.id };
			} else {
				domain->anchors.push_back({ *newest, hold, rest, a_reservoir.id });
			}
		} else if (held != domain->anchors.end()) {
			held->point = hold;
		}
		return true;
	}

	FluidManager::Domain* FluidManager::FindDomain(std::uint32_t a_id)
	{
		if (a_id == 0) {
			return nullptr;
		}
		auto it = std::ranges::find_if(_domains, [&](const auto& d) { return d->id == a_id; });
		return it != _domains.end() ? it->get() : nullptr;
	}

	bool FluidManager::Holds(const Domain& a_domain, RE::Actor* a_actor, const RE::NiPoint3& a_point)
	{
		const RE::NiPoint3 offset = a_point - a_domain.origin;
		return !a_domain.broken && a_domain.cell && a_domain.cell == a_actor->GetParentCell() && std::hypot(offset.x, offset.y) < kDomainReach &&
		       std::abs(offset.z) < kDomainReach;
	}

	FluidManager::Domain* FluidManager::DomainFor(RE::Actor* a_actor, const RE::NiPoint3& a_point, const std::vector<RE::ActorHandle>& a_hosts)
	{
		const auto& settings = Settings::Get();
		auto*       cell = a_actor->GetParentCell();
		if (!cell) {
			return nullptr;
		}
		float ground = a_actor->GetPosition().z;
		for (const auto& handle : a_hosts) {
			if (const auto host = handle.get()) {
				ground = std::min(ground, host->GetPosition().z);
			}
		}
		if (const auto hit = GroundBelow(cell, a_point)) {
			ground = *hit;
		}
		for (auto& domain : _domains) {
			const RE::NiPoint3 offset = a_point - domain->origin;
			if (!domain->broken && domain->cell == cell && std::abs(domain->origin.z - ground) < kDomainStep &&
				std::hypot(offset.x, offset.y) < kDomainReach) {
				for (const auto& handle : a_hosts) {
					if (std::ranges::find(domain->hosts, handle) == domain->hosts.end()) {
						domain->hosts.push_back(handle);
					}
				}
				return domain.get();
			}
		}
		if (_domains.size() >= kMaxDomains) {
			Release(*_domains.front());
			_domains.erase(_domains.begin());
		}
		auto domain = std::make_unique<Domain>();
		domain->id = ++_nextDomain;
		domain->origin = { a_point.x, a_point.y, ground };
		if (settings.debugLog) {   // 0.8.0.9o
			logger::info("semen pool {}: its floor at {:.1f} (the spray at {:.1f}, {} at {:.1f}; floor search stopped on {})", _nextDomain, ground, a_point.z,
				a_actor->GetDisplayFullName(), a_actor->GetPosition().z, g_lastHit.empty() ? std::string("nothing") : g_lastHit);
		}
		domain->cell = cell;
		domain->hosts = a_hosts;
		domain->blobs.reserve(kMaxBlobs);
		domain->ropes.reserve(kMaxRopes);
		domain->solver = std::make_unique<Fluid::Solver>(kSpacing, SemenParameters());
		if (settings.debugLog) {
			logger::info("semen pool {} opened, floor {:.1f} units below the emitter", domain->id,
				a_point.z - ground);
		}
		_domains.push_back(std::move(domain));
		return _domains.back().get();
	}

	bool FluidManager::Attach(Domain& a_domain)
	{
		RE::NiAVObject* host = nullptr;
		RE::NiAVObject* player = nullptr;
		for (const auto& handle : a_domain.hosts) {
			const auto actor = handle.get();
			auto*      model = actor ? actor->Get3D(false) : nullptr;
			if (!model || !model->parent) {
				continue;
			}
			if (actor->IsPlayerRef()) {
				player = player ? player : model;
			} else if (!host) {
				host = model;
			}
		}
		if (!host) {
			host = player;
		}
		if (!host) {
			return false;
		}
		RE::NiNode* parent = host->parent;
		if (!a_domain.root) {
			a_domain.root.reset(RE::NiNode::Create(0));
			if (!a_domain.root) {
				return false;
			}
			a_domain.root->name = "OStrandsFluid";
			a_domain.root->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw);
		}
		if (a_domain.root->parent != parent) {
			if (a_domain.root->parent) {
				a_domain.root->parent->DetachChild2(a_domain.root.get());
			}
			parent->AttachChild(a_domain.root.get(), true);
		}
		a_domain.root->local = parent->world.Invert();
		a_domain.root->SetAppCulled(!a_domain.diagnostic && host->GetAppCulled());
		return true;
	}

	void FluidManager::Simulate(Domain& a_domain, float a_delta)
	{
		a_domain.age += a_delta;
		if (a_domain.particles.empty()) {
			a_domain.accumulator = 0.0f;
			return;
		}
		a_domain.accumulator = std::min(a_domain.accumulator + a_delta, kMaxSteps * kStep);
		auto& capsules = a_domain.capsules;
		auto& holes = a_domain.holes;
		auto& patches = a_domain.skin.Patches();
		capsules.clear();
		holes.clear();
		patches.clear();
		const auto add = [&](std::span<const Body::Capsule> a_shapes) {
			for (const auto& capsule : a_shapes) {
				capsules.push_back({ ToLocal(a_domain, capsule.a), ToLocal(a_domain, capsule.b), capsule.radius / kUnitsPerMeter,
					ToVec(capsule.velocityA / kUnitsPerMeter), ToVec(capsule.velocityB / kUnitsPerMeter) });
			}
		};
		Vec3 low = a_domain.particles.front().position;
		Vec3 high = low;
		for (const auto& particle : a_domain.particles) {
			low = { std::min(low.x, particle.position.x), std::min(low.y, particle.position.y), std::min(low.z, particle.position.z) };
			high = { std::max(high.x, particle.position.x), std::max(high.y, particle.position.y), std::max(high.z, particle.position.z) };
		}
		low = low - Vec3{ kSkinMargin, kSkinMargin, kSkinMargin };
		high = high + Vec3{ kSkinMargin, kSkinMargin, kSkinMargin };
		const bool hoverOn = Settings::Get().lordHover;
		for (const auto& handle : a_domain.hosts) {
			const auto actor = handle.get();
			const auto surface = Body::SurfaceOf(actor.get());
			// 0.8.0.8: a hovering Vampire Lord - below his hips nothing holds it, so it drips straight off
			float floorZ = -1.0e9f;
			if (hoverOn && Colossal::Levitating(actor.get())) {
				auto* root = actor->Get3D(false);
				auto* pelvis = root ? root->GetObjectByName(Names::Get().pelvis) : nullptr;
				if (pelvis) {
					floorZ = pelvis->world.translate.z - 4.0f * root->world.scale;
				}
			}
			if (surface.patches.empty()) {
				for (const auto& capsule : Body::Of(actor.get())) {
					if (capsule.a.z >= floorZ || capsule.b.z >= floorZ) {
						add(std::span<const Body::Capsule>(&capsule, 1));
					}
				}
				add(Body::ShaftOf(actor.get()));
				continue;
			}
			for (const auto& patch : surface.patches) {
				if (patch.position.z < floorZ) {
					continue;
				}
				const Vec3 position = ToLocal(a_domain, patch.position);
				if (position.x < low.x || position.y < low.y || position.z < low.z || position.x > high.x || position.y > high.y ||
					position.z > high.z) {
					continue;
				}
				patches.push_back({ position, ToVec(patch.normal), ToVec(patch.velocity / kUnitsPerMeter) });
			}
			add(surface.extras);
		}
		a_domain.skin.Build(kSkinCell);

		for (const auto& emitter : _emitters) {
			if (emitter.domain == a_domain.id && emitter.hasNozzle) {
				holes.push_back({ ToLocal(a_domain, emitter.lastNozzle), kNozzleHole / kUnitsPerMeter });
			}
		}
		std::vector<Point> rim;
		RE::NiPoint3       center;
		RE::NiPoint3       inward;
		for (const auto& [handle, opening] : a_domain.openings) {
			const auto actor = handle.get();
			auto*      root = actor ? actor->Get3D(false) : nullptr;
			if (root && !FindOpening(root, opening, rim, center, inward)) {
				holes.push_back({ ToLocal(a_domain, center), kHoleRadius * root->world.scale / kUnitsPerMeter });
			}
		}
		SampleGround(a_domain);
		if (a_domain.custom) {
			const auto& p = a_domain.profile;
			a_domain.solver->Configure({ 4, p.cohesion, p.viscosity, 9.81f, p.stretch, 30.0f, a_domain.stick >= 0.0f ? a_domain.stick : Settings::Get().semenStickiness });
		} else {
			a_domain.solver->Configure(SemenParameters(a_domain.creature));
		}
		const Fluid::Colliders colliders{ capsules, holes, &a_domain.skin };
		int                    steps = 0;
		while (a_domain.accumulator >= kStep && steps < kMaxSteps) {
			a_domain.solver->Step(a_domain.particles, a_domain.anchors, colliders, a_domain.ground, kStep);
			a_domain.accumulator -= kStep;
			++steps;
		}
		if (steps == kMaxSteps) {
			a_domain.accumulator = 0.0f;
		}
		std::erase_if(a_domain.anchors, [](const Fluid::Anchor& a_anchor) { return a_anchor.rest <= 0.0f; });
		ReleaseMouthRuns(a_domain);
	}

	// 0.8.0.8: a dribble from a corner of the mouth clings for a moment, then lets go and drips off the side of his jaw
	// (left to the skin it ran down to the lowest point, the middle of his chin, and poured off there)
	void FluidManager::ReleaseMouthRuns(Domain& a_domain)
	{
		if (a_domain.mouthRuns.empty()) {
			return;
		}
		constexpr float kCling = 0.2f;    // seconds on the skin before it lets go (0.8.0.9: was 0.45)
		for (auto& particle : a_domain.particles) {
			if (!particle.touching) {
				continue;
			}
			auto it = a_domain.mouthRuns.find(particle.run);
			if (it == a_domain.mouthRuns.end() || a_domain.age - it->second.born < kCling) {
				continue;
			}
			const auto actor = it->second.actor.get();
			auto*      root = actor ? actor->Get3D(false) : nullptr;
			auto*      head = root ? root->GetObjectByName(Names::Get().head) : nullptr;
			if (!head) {
				continue;
			}
			Fluid::Vec3 away = particle.position - ToLocal(a_domain, head->world.translate);
			if (Fluid::Dot(away, away) > (16.0f / kUnitsPerMeter) * (16.0f / kUnitsPerMeter) * root->world.scale * root->world.scale) {
				continue;   // only on his face and jaw - where it lands (his chest, the floor) it stays
			}
			away.z = 0.0f;
			const float length = std::sqrt(Fluid::Dot(away, away));
			away = length > 1e-5f ? away * (1.0f / length) : Fluid::Vec3{ 0.0f, 0.0f, 0.0f };
			particle.touching = false;
			particle.surface = -1;
			particle.velocity += away * 0.35f + Fluid::Vec3{ 0.0f, 0.0f, -0.15f };
		}
		std::erase_if(a_domain.mouthRuns, [&](const auto& a_entry) { return a_domain.age - a_entry.second.born > 20.0f; });
	}

	void FluidManager::SampleGround(Domain& a_domain)
	{
		auto* world = a_domain.cell ? a_domain.cell->GetbhkWorld() : nullptr;
		if (!world) {
			return;
		}
		auto&                             ground = a_domain.ground;
		std::unordered_set<std::uint64_t> seen;
		int                               budget = kGroundBudget;
		for (const auto& particle : a_domain.particles) {
			if (particle.asleep || budget <= 0) {
				continue;
			}
			const int x = ground.Node(particle.position.x);
			const int y = ground.Node(particle.position.y);
			for (int dx = 0; dx <= 1 && budget > 0; ++dx) {
				for (int dy = 0; dy <= 1 && budget > 0; ++dy) {
					const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x + dx)) << 32) | static_cast<std::uint32_t>(y + dy);
					if (ground.Known(x + dx, y + dy) || !seen.insert(key).second) {
						continue;
					}
					--budget;
					const RE::NiPoint3 point = ToWorld(a_domain, { static_cast<float>(x + dx) * ground.Cell(), static_cast<float>(y + dy) * ground.Cell(), 0.0f });
					// 0.8.0.9o: the search starts just above the drop itself, not 80 units above the pool's floor - under an arch,
					// a beam, a branch or a ledge the first thing it met was that, and the pool's floor was put on top of it: the
					// spill came to rest in the air at the height of his partner's head (Helgen's ruined doorways)
					const float        dropZ = ToWorld(a_domain, particle.position).z;
					const float        fromZ = std::min(point.z + kGroundAbove, std::max(dropZ, point.z) + 12.0f);
					const auto         hit = CastDown(world, RE::NiPoint3{ point.x, point.y, fromZ }, point - RE::NiPoint3{ 0.0f, 0.0f, kGroundBelow });
					// 0.8.0.9n: no floor found under it - the bottom of the search, not the spray's own height: a missed cast
					// (ground with no collision there, or a floor further down) put a floor at the height the climax started, and the
					// drops came to rest on it in the air, never counted as hanging (they were "on the floor") and never faded
					ground.Set(x + dx, y + dy, hit ? (*hit - a_domain.origin.z) / kUnitsPerMeter : (point.z - kGroundBelow - a_domain.origin.z) / kUnitsPerMeter);
					if (hit && *hit - a_domain.origin.z > 15.0f && Settings::Get().debugLog) {   // 0.8.0.9o: a floor well above the pool's own
						static int told = 0;
						if (told++ < 40)
							logger::info("semen pool {}: floor found {:.1f} above its own at {:.0f},{:.0f} (the drop at {:.1f} above) - on {}", a_domain.id,
								*hit - a_domain.origin.z, point.x, point.y, dropZ - a_domain.origin.z, g_lastHit);
					}
				}
			}
		}
	}

	void FluidManager::Expire(Domain& a_domain, float a_delta)
	{
		auto& particles = a_domain.particles;
		bool  expired = false;
		const float wash = Stains::WashRate(a_domain.origin, a_domain.cell, a_domain.hosts) *   // 0.8.0.8: rain / water
		                   Stains::LordRate(a_domain.origin, a_domain.cell, a_domain.hosts);    //   ... a Vampire Lord: cold, the sun
		const float fade = Settings::Get().fluidFade;
		for (auto& particle : particles) {
			particle.life -= a_delta * wash;
			if (particle.hover > kHoverFade) {   // 0.8.0.9i: stuck hanging in the air - it fades out (quickly) instead of staying
				particle.life = std::min(particle.life, fade * 0.25f);
			}
			// 0.8.0.9n: and one fallen far below where it started (no floor caught it) is gone
			if (particle.position.z < -(kGroundBelow * 0.8f) / kUnitsPerMeter) {
				particle.life = 0.0f;
			}
			expired = expired || particle.life <= 0.0f;
		}
		if (!expired) {
			return;
		}
		std::vector<std::size_t> remap(particles.size(), Fluid::kNone);
		std::size_t              write = 0;
		bool                     previousKept = false;
		for (std::size_t read = 0; read < particles.size(); ++read) {
			if (particles[read].life <= 0.0f) {
				if (previousKept) {
					particles[write - 1].link = 0.0f;
				}
				previousKept = false;
				continue;
			}
			remap[read] = write;
			particles[write++] = particles[read];
			previousKept = true;
		}
		particles.resize(write);
		for (auto& blob : a_domain.blobs) {
			if (blob.live) {
				blob.seed = blob.seed < remap.size() ? remap[blob.seed] : Fluid::kNone;
				blob.live = blob.seed != Fluid::kNone;
			}
		}
		std::erase_if(a_domain.anchors, [&](Fluid::Anchor& a_anchor) {
			a_anchor.particle = a_anchor.particle < remap.size() ? remap[a_anchor.particle] : Fluid::kNone;
			return a_anchor.particle == Fluid::kNone;
		});
	}

	FluidManager::Meshes& FluidManager::MeshesFor()
	{
		auto& meshes = _meshes;
		if (meshes.failed || (meshes.blob && meshes.rope)) {
			return meshes;
		}
		RE::BSModelDB::DBTraits::ArgsType args{};
		for (auto [path, target] : { std::pair{ kBlobPath, &meshes.blob }, std::pair{ kRopePath, &meshes.rope } }) {
			const auto error = RE::BSModelDB::Demand(path, *target, args);
			if (error != RE::BSResource::ErrorCode::kNone || !*target) {
				logger::error("could not load meshes\\{} (error {}); semen stays invisible", path, std::to_underlying(error));
				meshes.failed = true;
				return meshes;
			}
		}
		if (_directions.empty()) {
			for (std::size_t i = 0;; ++i) {
				auto* bone = meshes.blob->GetObjectByName(std::format("Blob{:02}", i));
				if (!bone) {
					break;
				}
				_directions.push_back(Fluid::Normalize(ToVec(bone->local.translate), { 0.0f, 0.0f, 1.0f }));
			}
			_scratch.resize(_directions.size());
		}
		if (_directions.size() < 12 || !meshes.rope->GetObjectByName(std::format("Rope{:02}", kRopeBones - 1))) {
			logger::error("semen meshes are from another version; reinstall OStrands");
			meshes.failed = true;
		}
		return meshes;
	}

	RE::NiNode* FluidManager::CollisionMesh()
	{
		if (!_collisionMesh && !_collisionMeshFailed) {
			RE::BSModelDB::DBTraits::ArgsType args{};
			const auto error = RE::BSModelDB::Demand(kCollisionPath, _collisionMesh, args);
			if (error != RE::BSResource::ErrorCode::kNone || !_collisionMesh ||
				!_collisionMesh->GetObjectByName(MeshNames::Get().ropeShape)) {
				_collisionMeshFailed = true;
			}
			for (std::size_t b = 0; !_collisionMeshFailed && b < kRopeBones; ++b) {
				_collisionMeshFailed = !_collisionMesh->GetObjectByName(std::format("Rope{:02}", b));
			}
			if (_collisionMeshFailed) {
				logger::error("collision display: missing or incompatible meshes\\{}; reinstall the debug assets", kCollisionPath);
				_collisionMesh.reset();
			}
		}
		return _collisionMesh.get();
	}

	void FluidManager::Shade(Domain& a_domain, RE::NiAVObject* a_root)
	{
		if (a_domain.diagnostic) {
			return;
		}
		const auto& settings = Settings::Get();
		const auto& names = MeshNames::Get();
		for (const auto& name : { names.blobShape, names.ropeShape }) {
			auto* shape = a_root->GetObjectByName(name);
			auto* geometry = shape ? shape->AsGeometry() : nullptr;
			auto* shader = geometry ? geometry->GetGeometryRuntimeData().shaderProperty.get() : nullptr;
			if (!shader) {
				continue;
			}
			shader->SetMaterialAlpha(settings.semenOpacity);
			if (shader->GetMaterialType() == RE::BSShaderMaterial::Type::kLighting) {
				if (auto* material = static_cast<RE::BSLightingShaderMaterialBase*>(shader->GetBaseMaterial())) {
					material->specularColorScale = settings.shine;
					material->specularPower = settings.gloss;
				}
				// 0.8.0.7: glowing semen - only the emissive colour here (the own-emit flag is set once, in Tint, before the
				// geometry is set up); semen that does not glow is left exactly as the mesh has it
				if (a_domain.glow[3] > 0.0f) {
					if (auto* lighting = netimmerse_cast<RE::BSLightingShaderProperty*>(shader)) {
						if (lighting->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kOwnEmit)) {
							if (lighting->emissiveColor) {
								*lighting->emissiveColor = RE::NiColor{ a_domain.glow[0], a_domain.glow[1], a_domain.glow[2] };
							}
							lighting->emissiveMult = a_domain.glow[3];
						}
					}
				}
			}
		}
	}

	bool FluidManager::CloneBlob(Blob& a_blob)
	{
		auto& meshes = MeshesFor();
		auto* clone = meshes.failed ? nullptr : meshes.blob->Clone();
		auto* node = clone ? clone->AsNode() : nullptr;
		if (!node) {
			return false;
		}
		a_blob.root.reset(node);
		a_blob.bones.clear();
		for (std::size_t i = 0; i < _directions.size(); ++i) {
			auto* bone = node->GetObjectByName(std::format("Blob{:02}", i));
			if (!bone) {
				return false;
			}
			a_blob.bones.push_back(bone);
		}
		node->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw);
		if (auto* shape = node->GetObjectByName(MeshNames::Get().blobShape)) {
			shape->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw);
		}
		++_statClones;
		return true;
	}

	bool FluidManager::CloneRope(Rope& a_rope, RE::NiNode* a_mesh)
	{
		auto* clone = a_mesh ? a_mesh->Clone() : nullptr;
		auto* node = clone ? clone->AsNode() : nullptr;
		if (!node) {
			return false;
		}
		a_rope.root.reset(node);
		for (std::size_t i = 0; i < kRopeBones; ++i) {
			a_rope.bones[i] = node->GetObjectByName(std::format("Rope{:02}", i));
			if (!a_rope.bones[i]) {
				return false;
			}
		}
		node->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw);
		if (auto* shape = node->GetObjectByName(MeshNames::Get().ropeShape)) {
			shape->GetFlags().set(RE::NiAVObject::Flag::kAlwaysDraw);
		}
		++_statClones;
		return true;
	}

	FluidManager::Blob* FluidManager::AcquireBlob(Domain& a_domain)
	{
		for (auto& blob : a_domain.blobs) {
			if (!blob.used) {
				blob.used = true;
				return &blob;
			}
		}
		if (a_domain.blobs.size() >= kMaxBlobs) {
			return nullptr;
		}
		Blob blob;
		if (!_spareBlobs.empty()) {
			blob = std::move(_spareBlobs.back());
			_spareBlobs.pop_back();
		} else if (_cloneBudget <= 0 || (--_cloneBudget, !CloneBlob(blob))) {
			return nullptr;
		}
		blob.root->local = RE::NiTransform{};
		a_domain.root->AttachChild(blob.root.get(), true);
		Shade(a_domain, blob.root.get());
		Tint(a_domain, blob.root.get(), blob.tint);
		blob.used = true;
		a_domain.blobs.push_back(std::move(blob));
		return &a_domain.blobs.back();
	}

	FluidManager::Rope* FluidManager::AcquireRope(Domain& a_domain)
	{
		for (auto& rope : a_domain.ropes) {
			if (!rope.used) {
				rope.used = true;
				return &rope;
			}
		}
		const auto limit = a_domain.diagnostic ? kMaxDebugShapes : kMaxRopes;
		if (a_domain.ropes.size() >= limit) {
			return nullptr;
		}
		Rope rope;
		if (a_domain.diagnostic) {
			if (!CloneRope(rope, CollisionMesh())) {
				return nullptr;
			}
		} else if (!_spareRopes.empty()) {
			rope = std::move(_spareRopes.back());
			_spareRopes.pop_back();
		} else if (_cloneBudget <= 0 || (--_cloneBudget, !CloneRope(rope, MeshesFor().failed ? nullptr : _meshes.rope.get()))) {
			return nullptr;
		}
		rope.root->local = RE::NiTransform{};
		a_domain.root->AttachChild(rope.root.get(), true);
		Shade(a_domain, rope.root.get());
		Tint(a_domain, rope.root.get(), rope.tint);
		rope.used = true;
		a_domain.ropes.push_back(std::move(rope));
		return &a_domain.ropes.back();
	}

	void FluidManager::PoseBlob(Domain& a_domain, Blob& a_blob)
	{
		for (std::size_t i = 0; i < a_blob.bones.size(); ++i) {
			RE::NiTransform world;
			world.translate = ToWorld(a_domain, a_blob.surface[i].position);
			world.rotate = ArcRotation(_directions[i], a_blob.surface[i].normal);
			a_blob.bones[i]->local = world;
		}
		a_blob.root->SetAppCulled(false);
	}

	void FluidManager::PoseDrop(Domain& a_domain, Blob& a_blob, Vec3 a_center, float a_radius, Vec3 a_velocity, std::optional<Vec3> a_contact)
	{
		const float flying = a_contact ? 0.0f : std::max(Fluid::Length(a_velocity) - kStreakStart, 0.0f);
		const float stretch = 1.0f + std::min(flying * kStreak, kMaxStretch - 1.0f);
		const Vec3  along = Fluid::Normalize(a_velocity, { 0.0f, 0.0f, 1.0f });
		const float splat = a_contact ? Settings::Get().splats : 0.0f;   // 0.8.0.7: flatter and wider where it lands on skin
		const float squash = a_contact ? kSquash * (1.0f - 0.55f * splat) : 1.0f;
		const Vec3  normal = a_contact ? *a_contact : Vec3{ 0.0f, 0.0f, 1.0f };
		a_radius *= a_domain.size;   // 0.8.0.6: a Colossal Load's globs are bigger
		const Vec3  center = a_contact ? a_center - normal * (a_radius * (1.0f - squash) * 0.7f) : a_center;
		for (std::size_t i = 0; i < a_blob.bones.size(); ++i) {
			const Vec3      direction = _directions[i];
			Vec3            offset = Stretch(Stretch(direction, along, stretch), normal, squash);
			if (splat > 0.0f) {   // spread out across the skin (keeps roughly its volume)
				const float n = Fluid::Dot(offset, normal);
				offset = normal * n + (offset - normal * n) * (1.0f + 0.5f * splat);
			}
			const Vec3      facing = Fluid::Normalize(Stretch(Stretch(direction, along, 1.0f / stretch), normal, 1.0f / squash), direction);
			RE::NiTransform world;
			world.translate = ToWorld(a_domain, center + offset * a_radius);
			world.rotate = ArcRotation(direction, facing);
			a_blob.bones[i]->local = world;
		}
		a_blob.live = false;
		a_blob.root->SetAppCulled(false);
	}

	void FluidManager::PoseRope(Domain& a_domain, Rope& a_rope, std::size_t a_begin, std::size_t a_end, const Fluid::Anchor* a_anchor)
	{
		const float fade = std::max(Settings::Get().fluidFade, 1e-3f);
		auto&       points = _ropePoints;
		points.assign(a_domain.particles.begin() + a_begin, a_domain.particles.begin() + a_end);
		if (a_anchor) {
			Fluid::Particle tip = points.back();
			tip.position = a_anchor->point;
			points.push_back(tip);
		}
		const std::size_t count = points.size();
		auto&             along = _ropeAlong;
		along.assign(count, 0.0f);
		for (std::size_t k = 1; k < count; ++k) {
			along[k] = along[k - 1] + Fluid::Length(points[k].position - points[k - 1].position);
		}
		const float nominal = std::sqrt(kVolume / (std::numbers::pi_v<float> * kSlotSpacing * kSpacing));
		const float total = along.back();
		const float cap = nominal;
		const auto  gapAt = [&](std::size_t k) {
			const std::size_t lo = k > 0 ? k - 1 : 0;
			const std::size_t hi = std::min(k + 2, count - 1);
			return (along[hi] - along[lo]) / static_cast<float>(std::max<std::size_t>(hi - lo, 1));
		};

		std::array<RE::NiPoint3, kRopeBones> positions{};
		std::array<float, kRopeBones>        radii{};
		std::size_t                          segment = 0;
		for (std::size_t b = 0; b < kRopeBones; ++b) {
			const float t = static_cast<float>(b) / static_cast<float>(kRopeBones - 1);
			const float s = -cap + (total + 2.0f * cap) * t;
			const float clamped = std::clamp(s, 0.0f, total);
			while (segment + 2 < count && along[segment + 1] < clamped) {
				++segment;
			}
			const auto& a = points[segment];
			const auto& c = points[std::min(segment + 1, count - 1)];
			const float length = along[std::min(segment + 1, count - 1)] - along[segment];
			const float u = length > 1e-6f ? std::clamp((clamped - along[segment]) / length, 0.0f, 1.0f) : 0.0f;
			Vec3        point = a.position + (c.position - a.position) * u;
			const Vec3  tangent = Fluid::Normalize(c.position - a.position, { 0.0f, 0.0f, 1.0f });
			if (s < 0.0f) {
				point = point + tangent * s;
			} else if (s > total) {
				point = point + tangent * (s - total);
			}
			const float gap = std::max(gapAt(segment), 0.3f * kSpacing);
			float       radius = std::clamp(std::sqrt(kVolume / (std::numbers::pi_v<float> * gap)), 0.2f * nominal, 1.6f * nominal);
			const float weight = std::clamp((a.life + (c.life - a.life) * u) / fade, 0.0f, 1.0f);
			radius *= std::sqrt(weight);
			if (b == 0 || (b + 1 == kRopeBones && !a_anchor)) {
				radius *= 0.55f;
			} else if (b == 1 || (b + 2 == kRopeBones && !a_anchor)) {
				radius *= 0.85f;
			}
			positions[b] = ToWorld(a_domain, point);
			radii[b] = radius;
		}
		for (auto& radius : radii) {
			radius *= kUnitsPerMeter * a_domain.size;   // 0.8.0.6: thicker ropes for a Colossal Load
		}
		Bend(a_rope, positions, radii);
	}

	void FluidManager::PoseCapsule(Rope& a_rope, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to, float a_radius)
	{
		static_assert(kRopeBones >= 4 && kRopeBones % 2 == 0);
		constexpr std::size_t half = kRopeBones / 2;
		const auto axis = Normalized(a_to - a_from, { 0.0f, 1.0f, 0.0f });
		std::array<RE::NiPoint3, kRopeBones> positions{};
		std::array<float, kRopeBones>        radii{};
		for (std::size_t b = 0; b < kRopeBones; ++b) {
			const bool first = b < half;
			const float t = static_cast<float>(b % half) / static_cast<float>(half - 1);
			const float angle = (t - (first ? 1.0f : 0.0f)) * std::numbers::pi_v<float> * 0.5f;
			positions[b] = (first ? a_from : a_to) + axis * (std::sin(angle) * a_radius);
			radii[b] = std::max(std::cos(angle), 0.0f) * a_radius;
		}
		Bend(a_rope, positions, radii);
	}

	void FluidManager::Bend(Rope& a_rope, const std::array<RE::NiPoint3, kRopeBones>& a_positions, const std::array<float, kRopeBones>& a_radii)
	{
		GeometryMath::UpdateFrames(a_rope.frames, a_positions, -1);
		for (std::size_t b = 0; b < kRopeBones; ++b) {
			RE::NiTransform world;
			world.rotate = Rotation(a_rope.frames[b]);
			world.translate = a_positions[b];
			world.scale = std::max(a_radii[b], 0.0005f);
			a_rope.bones[b]->local = world;
		}
		a_rope.root->SetAppCulled(false);
	}

	void FluidManager::Draw(Domain& a_domain)
	{
		const auto& settings = Settings::Get();
		auto&       meshes = MeshesFor();
		if (meshes.failed) {
			return;
		}
		auto& particles = a_domain.particles;
		a_domain.field.Rebuild(particles, kKernel, settings.fluidFade);
		const auto& field = a_domain.field;
		std::vector<std::size_t>  pooled;
		for (std::size_t i = 0; i < particles.size(); ++i) {
			if (!particles[i].asleep) {
				const float count = field.Count(particles[i].position);
				particles[i].bulk = particles[i].bulk ? count >= kBulkLeave : count >= kBulkEnter;
			}
			if (particles[i].bulk) {
				pooled.push_back(i);
			}
		}
		const auto clusters = Fluid::FindClusters(particles, pooled, 2.0f * kSpacing, a_domain.clusterGrid);
		std::vector<std::size_t> owner(particles.size(), Fluid::kNone);
		for (std::size_t c = 0; c < clusters.size(); ++c) {
			for (const auto member : clusters[c].members) {
				owner[member] = c;
			}
		}
		for (auto& blob : a_domain.blobs) {
			blob.used = false;
		}
		for (auto& rope : a_domain.ropes) {
			rope.used = false;
		}
		std::vector<std::vector<std::size_t>> hints(clusters.size());
		for (std::size_t b = 0; b < a_domain.blobs.size(); ++b) {
			auto& blob = a_domain.blobs[b];
			if (blob.live && blob.seed < particles.size() && owner[blob.seed] != Fluid::kNone) {
				hints[owner[blob.seed]].push_back(b);
				blob.used = true;
			} else {
				blob.live = false;
			}
		}

		const float blend = 1.0f - std::exp(-RE::GetSecondsSinceLastFrame() / kSmoothing);
		std::vector<std::size_t> claimed;
		struct Droplet
		{
			Vec3                center;
			float               radius;
			Vec3                velocity;
			std::optional<Vec3> contact;
		};
		std::vector<Droplet> droplets;
		const auto           contactOf = [&](std::span<const std::size_t> a_members, Vec3 a_center) -> std::optional<Vec3> {
			for (const auto m : a_members) {
				const auto& particle = particles[m];
				if (!particle.touching || particle.surface < 0) {
					continue;
				}
				const auto index = static_cast<std::size_t>(particle.surface);
				if (index < a_domain.capsules.size()) {
					const auto& capsule = a_domain.capsules[index];
					return Fluid::Normalize(particle.position - (capsule.a + (capsule.b - capsule.a) * particle.along), { 0.0f, 0.0f, 1.0f });
				}
				const auto& skin = a_domain.skin.Patches();
				if (index - a_domain.capsules.size() < skin.size()) {
					return skin[index - a_domain.capsules.size()].normal;
				}
			}
			if (a_center.z - a_domain.ground.Height(a_center.x, a_center.y) < kSpacing) {
				return Vec3{ 0.0f, 0.0f, 1.0f };
			}
			return std::nullopt;
		};
		const auto velocityOf = [&](std::span<const std::size_t> a_members) {
			Vec3 sum{};
			for (const auto m : a_members) {
				sum += particles[m].velocity;
			}
			return a_members.empty() ? sum : sum * (1.0f / static_cast<float>(a_members.size()));
		};
		const auto           weightOf = [&](std::span<const std::size_t> a_members) {
			float sum = 0.0f;
			for (const auto m : a_members) {
				sum += field.Weight(particles[m]);
			}
			return a_members.empty() ? 0.0f : sum / static_cast<float>(a_members.size());
		};
		for (std::size_t c = 0; c < clusters.size(); ++c) {
			const auto& cluster = clusters[c];
			if (cluster.members.size() < kBlobMinimum) {
				droplets.push_back({ cluster.center, Fluid::VolumeRadius(cluster.members.size(), kVolume) * std::cbrt(weightOf(cluster.members)),
					velocityOf(cluster.members), contactOf(cluster.members, cluster.center) });
				continue;
			}
			std::vector<std::size_t> seeds;
			for (const auto b : hints[c]) {
				seeds.push_back(a_domain.blobs[b].seed);
			}
			const bool settled = std::ranges::all_of(cluster.members, [&](std::size_t a_member) {
				return particles[a_member].asleep && particles[a_member].life > settings.fluidFade;
			});
			// 0.8.0.9n: a run of it lying along skin (most of it touching) is drawn as smooth drops pressed flat on the skin, piece by
			// piece - wrapped as one surface from its middle, a long thin smear came out as a crumpled white ribbon standing off him
			std::size_t touchingN = 0;
			for (const auto m : cluster.members) {
				if (particles[m].touching) {
					++touchingN;
				}
			}
			const bool onSkin = touchingN * 10 > cluster.members.size() * 6;
			for (const auto& piece : Fluid::SplitCluster(particles, cluster, kPieceRadius, seeds)) {
				Blob* blob = piece.hint != Fluid::kNone ? &a_domain.blobs[hints[c][piece.hint]] : AcquireBlob(a_domain);
				if (!blob) {
					continue;
				}
				if (piece.hint != Fluid::kNone) {
					claimed.push_back(hints[c][piece.hint]);
				}
				if (onSkin) {   // 0.8.0.9n
					PoseDrop(a_domain, *blob, piece.center, Fluid::VolumeRadius(piece.count, kVolume), Vec3{ 0.0f, 0.0f, 0.0f }, contactOf(cluster.members, piece.center));
					blob->seed = piece.seed;
					blob->live = true;
					blob->surface.clear();
					continue;
				}
				const bool warm = blob->live && blob->surface.size() == _directions.size();
				if (settled && warm && piece.hint != Fluid::kNone) {
					blob->seed = piece.seed;
					continue;
				}
				const auto previous = warm ? std::span<const Fluid::SurfacePoint>(blob->surface) : std::span<const Fluid::SurfacePoint>{};
				if (!Fluid::WrapSurface(field, particles[piece.seed].position, piece.extent + kKernel, kThreshold, _directions, previous, _scratch)) {
					PoseDrop(a_domain, *blob, piece.center, Fluid::VolumeRadius(piece.count, kVolume));
					continue;
				}
				if (warm) {
					for (std::size_t i = 0; i < _scratch.size(); ++i) {
						auto&       current = blob->surface[i];
						const auto& target = _scratch[i];
						current.position = current.position + (target.position - current.position) * blend;
						current.normal = Fluid::Normalize(current.normal + (target.normal - current.normal) * blend, target.normal);
						current.distance = target.distance;
					}
				} else {
					blob->surface = _scratch;
				}
				blob->seed = piece.seed;
				blob->live = true;
				PoseBlob(a_domain, *blob);
			}
		}
		for (auto& hinted : hints) {
			for (const auto b : hinted) {
				if (std::ranges::find(claimed, b) == claimed.end()) {
					a_domain.blobs[b].used = false;
					a_domain.blobs[b].live = false;
				}
			}
		}

		std::size_t                                   ropes = 0;
		for (const auto& run : Fluid::FindRuns(particles)) {
			const auto held = std::ranges::find_if(a_domain.anchors, [&](const Fluid::Anchor& a) { return a.particle + 1 == run.end; });
			const auto* anchor = held != a_domain.anchors.end() ? &*held : nullptr;
			if (settings.debugLog && !anchor && run.Size() >= 2 && run.Size() <= 4) {
				Watch(a_domain, run);
			}
			if (!anchor && run.Size() >= 2 && run.Size() <= 4) {   // 0.8.0.9h
				Calm(a_domain, run);
			}
			// 0.8.0.9i: a lone drop or a short string (up to 3) come to rest on the floor, away from a puddle, settles: it stops
			// being simulated (no more creeping, spinning or jiggling) until something knocks it hard. Puddles keep moving.
			if (!anchor && run.Size() <= 3) {
				bool lone = true;
				for (std::size_t i = run.begin; i < run.end && lone; ++i) {
					const auto& p = particles[i];
					lone = !p.touching && p.position.z - a_domain.ground.Height(p.position.x, p.position.y) < kSpacing &&
					        Fluid::Length(p.velocity) < kSettleSpeed && field.BulkCount(p.position) <= kCovered;
				}
				// a puddle close by (a few cm): it runs into it instead of settling on its own
				std::optional<Vec3> join;
				if (lone) {
					const auto& p0 = particles[run.begin];
					float       best = kMergeReach * kMergeReach;
					for (const auto& q : particles)
						if (q.bulk && !q.touching && q.position.z - a_domain.ground.Height(q.position.x, q.position.y) < kSpacing)
							if (const float d2 = Fluid::LengthSquared(q.position - p0.position); d2 < best && d2 > kSpacing * kSpacing) {
								best = d2;
								join = q.position;
							}
				}
				if (lone && join)
					for (std::size_t i = run.begin; i < run.end; ++i) {
						auto&      p = particles[i];
						Vec3       to = *join - p.position;
						to.z = 0.0f;
						p.asleep = false;
						p.settled = false;
						p.idle = 0.0f;
						p.velocity = Fluid::Normalize(to, {}) * kMergeSpeed;
					}
				else if (lone)
					for (std::size_t i = run.begin; i < run.end; ++i) {
						auto& p = particles[i];
						p.asleep = true;
						p.settled = true;
						p.velocity = {};
					}
			}
			if (run.Size() >= 2 || anchor) {
				if (Rope* rope = AcquireRope(a_domain)) {
					PoseRope(a_domain, *rope, run.begin, run.end, anchor);
					++ropes;
				}
				continue;
			}
			const auto& single = particles[run.begin];
			if (field.BulkCount(single.position) > kCovered) {
				continue;
			}
			const std::size_t index = run.begin;
			droplets.push_back({ single.position, Fluid::VolumeRadius(1, kVolume) * std::cbrt(field.Weight(single)), single.velocity,
				contactOf({ &index, 1 }, single.position) });
		}
		for (const auto& anchor : a_domain.anchors) {
			if (anchor.particle < particles.size() && particles[anchor.particle].bulk) {
				if (Rope* rope = AcquireRope(a_domain)) {
					PoseRope(a_domain, *rope, anchor.particle, anchor.particle + 1, &anchor);
					++ropes;
				}
			}
		}
		for (const auto& droplet : droplets) {
			if (droplet.radius <= 0.0f) {
				continue;
			}
			if (Blob* blob = AcquireBlob(a_domain)) {
				PoseDrop(a_domain, *blob, droplet.center, droplet.radius, droplet.velocity, droplet.contact);
			}
		}

		std::size_t blobs = 0;
		for (auto& blob : a_domain.blobs) {
			if (blob.used) {
				++blobs;
			} else {
				blob.live = false;
				blob.root->SetAppCulled(true);
			}
		}
		for (auto& rope : a_domain.ropes) {
			if (!rope.used) {
				rope.root->SetAppCulled(true);
			}
		}
		Reshade(a_domain);
		RE::NiUpdateData update{};
		a_domain.root->Update(update);
		a_domain.shownBlobs = blobs;
		a_domain.shownRopes = ropes;
		a_domain.pooled = pooled.size();
	}

	// 0.8.0.9h: a short string of drops lying on skin could spin on the spot (its two ends moving opposite ways, fast) - the
	// rope drawn through it turned like a little wheel (on the tip of a schlong, say). Lying still, its drops move together:
	// what turns them round each other is taken out
	void FluidManager::Calm(Domain& a_domain, const Fluid::Run& a_run)
	{
		auto&       particles = a_domain.particles;
		const auto& first = particles[a_run.begin];
		const auto& last = particles[a_run.end - 1];
		const Vec3  span = last.position - first.position;
		const float length = Fluid::Length(span);
		if (length < 1e-4f) {
			return;
		}
		const bool resting = std::all_of(particles.begin() + static_cast<std::ptrdiff_t>(a_run.begin), particles.begin() + static_cast<std::ptrdiff_t>(a_run.end),
			[&](const Fluid::Particle& a_particle) {
				return a_particle.touching || a_particle.position.z - a_domain.ground.Height(a_particle.position.x, a_particle.position.y) < kSpacing;
			});
		if (!resting) {
			return;
		}
		const Vec3  axis = span * (1.0f / length);
		const Vec3  relative = last.velocity - first.velocity;
		const float turn = Fluid::Length(relative - axis * Fluid::Dot(relative, axis)) / length;
		if (turn < kSpinning * 0.5f) {
			return;
		}
		Vec3 mean{};
		for (std::size_t i = a_run.begin; i < a_run.end; ++i) {
			mean = mean + particles[i].velocity;
		}
		mean = mean * (1.0f / static_cast<float>(a_run.Size()));
		for (std::size_t i = a_run.begin; i < a_run.end; ++i) {
			particles[i].velocity = mean + (particles[i].velocity - mean) * 0.1f;
		}
	}

	void FluidManager::Watch(Domain& a_domain, const Fluid::Run& a_run)
	{
		const auto& particles = a_domain.particles;
		const auto& first = particles[a_run.begin];
		const auto& last = particles[a_run.end - 1];
		const Vec3  span = last.position - first.position;
		const float length = Fluid::Length(span);
		if (length < 1e-4f) {
			return;
		}
		const Vec3 axis = span * (1.0f / length);
		const Vec3 relative = last.velocity - first.velocity;
		const bool resting = std::all_of(particles.begin() + static_cast<std::ptrdiff_t>(a_run.begin), particles.begin() + static_cast<std::ptrdiff_t>(a_run.end),
			[&](const Fluid::Particle& a_particle) {
				return a_particle.touching || a_particle.position.z - a_domain.ground.Height(a_particle.position.x, a_particle.position.y) < kSpacing;
			});
		if (!resting) {
			return;
		}
		const float turn = Fluid::Length(relative - axis * Fluid::Dot(relative, axis)) / length;
		if (turn < kSpinning) {
			return;
		}
		++a_domain.spinning;
		if (!a_domain.spinSample.empty()) {
			return;
		}
		a_domain.spinSample = std::format("{} linked turning {:.0f} deg/s:", a_run.Size(), turn * 180.0f / std::numbers::pi_v<float>);
		for (std::size_t i = a_run.begin; i < a_run.end; ++i) {
			const auto&       particle = particles[i];
			const auto&       ground = a_domain.ground;
			const bool        known = ground.Known(ground.Node(particle.position.x), ground.Node(particle.position.y));
			const std::size_t surface = particle.surface < 0 ? 0 : static_cast<std::size_t>(particle.surface);
			const char*       on = !particle.touching ? "free" : surface < a_domain.capsules.size() ? "capsule" : "skin";
			a_domain.spinSample += std::format(" [{}{}, {:.1f} cm above {} floor, speed {:.2f} m/s, link {:.1f}]", on, particle.asleep ? " asleep" : "",
				(particle.position.z - ground.Height(particle.position.x, particle.position.y)) * 100.0f, known ? "measured" : "unmeasured",
				Fluid::Length(particle.velocity), particle.link / kSpacing);
		}
	}

	void FluidManager::Reshade(Domain& a_domain)
	{
		const auto& settings = Settings::Get();
		if (a_domain.opacity == settings.semenOpacity && a_domain.shine == settings.shine && a_domain.gloss == settings.gloss) {
			return;
		}
		for (auto& blob : a_domain.blobs) {
			Shade(a_domain, blob.root.get());
		}
		for (auto& rope : a_domain.ropes) {
			Shade(a_domain, rope.root.get());
		}
		a_domain.opacity = settings.semenOpacity;
		a_domain.shine = settings.shine;
		a_domain.gloss = settings.gloss;
	}

	void FluidManager::ShowShapes(float a_delta)
	{
		if (_debugAwaitingEditor) return;
		std::vector<RE::ActorHandle> actors;
		if (Settings::Get().showShapes) {
			const auto selected = RE::Console::GetSelectedRef();
			auto* actor = selected ? selected->As<RE::Actor>() : nullptr;
			if (actor && actor->Get3D(false)) {
				actors.push_back(actor->GetHandle());
			} else {
				for (const auto& [thread, members] : _scenes) {
					for (const auto& handle : members) {
						const auto member = handle.get();
						if (member && member->Get3D(false) && std::ranges::find(actors, handle) == actors.end()) {
							actors.push_back(handle);
						}
					}
				}
				if (actors.empty()) {
					if (auto* player = RE::PlayerCharacter::GetSingleton(); player && player->Get3D(false)) {
						actors.push_back(player->GetHandle());
					}
				}
			}
		}
		if (actors.empty()) {
			HideShapes();
			return;
		}
		if (_shapes && _shapes->hosts != actors) HideShapes();
		if (!_debugReady) {
			_debugStableTime += a_delta;
			_debugProbeTime -= a_delta;
			if (_debugProbeTime > 0.0f) return;
			_debugProbeTime = 0.25f;
			std::vector<std::uint64_t> signature;
			for (const auto& handle : actors) {
				const auto actor = handle.get();
				signature.push_back(Body::DebugMeshSignature(actor.get()));
			}
			const bool available = std::ranges::none_of(signature, [](auto value) { return value == 0; });
			if (!available || signature != _debugMeshSignature) _debugStableTime = 0.0f;
			_debugMeshSignature = std::move(signature);
			if (!available || _debugStableTime < 2.0f) return;
			_debugReady = true;
		}
		if (!CollisionMesh()) {
			HideShapes();
			return;
		}
		if (!_shapes) {
			_shapes = std::make_unique<Domain>();
			_shapes->diagnostic = true;
			_shapes->ropes.reserve(kMaxDebugShapes);
		}
		auto& domain = *_shapes;
		domain.hosts = actors;
		if (!Attach(domain)) {
			HideShapes();
			return;
		}
		domain.root->name = "OStrandsCollisionDebug";
		for (auto& rope : domain.ropes) {
			rope.used = false;
		}
		std::size_t missing = 0;
		const auto tube = [&](const RE::NiPoint3& a_from, const RE::NiPoint3& a_to, float a_radius) {
			if (Rope* rope = AcquireRope(domain)) {
				PoseCapsule(*rope, a_from, a_to, a_radius);
			} else {
				++missing;
			}
		};
		const auto sphere = [&](const RE::NiPoint3& a_center, float a_radius) { tube(a_center, a_center, a_radius); };
		std::vector<Point> rim;
		RE::NiPoint3       center;
		RE::NiPoint3       inward;
		for (const auto& handle : actors) {
			const auto actor = handle.get();
			auto*      root = actor ? actor->Get3D(false) : nullptr;
			if (!root) {
				continue;
			}
			if (const auto surface = Body::SurfaceOf(actor.get()); !surface.patches.empty()) {
				const std::size_t stride = std::max<std::size_t>(1, surface.patches.size() / kWrapDots);
				for (std::size_t k = 0; k < surface.patches.size(); k += stride) {
					sphere(surface.patches[k].position, kMarkerRadius);
				}
				for (const auto& capsule : surface.extras) {
					tube(capsule.a, capsule.b, capsule.radius);
				}
			} else {
				for (const auto& capsule : Body::Of(actor.get())) {
					tube(capsule.a, capsule.b, capsule.radius);
				}
				for (const auto& capsule : Body::ShaftOf(actor.get())) {
					tube(capsule.a, capsule.b, capsule.radius);
				}
			}
			if (HasSchlong(actor.get())) {
				if (const auto tip = Body::TipOf(actor.get())) {
					sphere(tip->point, kMarkerRadius);
					tube(tip->point, tip->point + tip->axis * kPointerLength, kMarkerRadius * 0.3f);
				}
			}
			for (const auto opening : { Opening::kVagina, Opening::kAnus, Opening::kMouth }) {
				if (!FindOpening(root, opening, rim, center, inward)) {
					sphere(center - inward * kExitDepth, kMarkerRadius);
				}
			}
		}
		for (auto& rope : domain.ropes) {
			if (!rope.used) {
				rope.root->SetAppCulled(true);
			}
		}
		if (missing && !domain.incompleteReported) {
			logger::warn("collision display incomplete: {} shapes could not be drawn (limit {}); select one actor in the console", missing, kMaxDebugShapes);
		}
		domain.incompleteReported = missing != 0;
		RE::NiUpdateData update{};
		domain.root->Update(update);
	}

	void FluidManager::HideShapes()
	{
		_debugReady = false;
		_debugStableTime = _debugProbeTime = 0.0f;
		_debugMeshSignature.clear();
		if (_shapes) {
			Release(*_shapes);
			_shapes.reset();
		}
	}

	void FluidManager::WaitForBodyEditor(bool a_wait)
	{
		HideShapes();
		_debugAwaitingEditor = a_wait;
	}

	void FluidManager::Release(Domain& a_domain)
	{
		if (a_domain.root && a_domain.root->parent) {
			a_domain.root->parent->DetachChild2(a_domain.root.get());
		}
		if (!a_domain.diagnostic && a_domain.root) {
			for (auto& blob : a_domain.blobs) {
				if (!blob.root || _spareBlobs.size() >= kMaxBlobs) {
					continue;
				}
				a_domain.root->DetachChild2(blob.root.get());
				blob.root->SetAppCulled(true);
				blob.used = false;
				blob.live = false;
				blob.surface.clear();
				_spareBlobs.push_back(std::move(blob));
			}
			for (auto& rope : a_domain.ropes) {
				if (!rope.root || _spareRopes.size() >= kMaxRopes) {
					continue;
				}
				a_domain.root->DetachChild2(rope.root.get());
				rope.root->SetAppCulled(true);
				rope.used = false;
				_spareRopes.push_back(std::move(rope));
			}
		}
		a_domain.blobs.clear();
		a_domain.ropes.clear();
		a_domain.root.reset();
		a_domain.particles.clear();
	}

	Vec3 FluidManager::ToLocal(const Domain& a_domain, const RE::NiPoint3& a_point) const
	{
		return ToVec((a_point - a_domain.origin) / kUnitsPerMeter);
	}

	RE::NiPoint3 FluidManager::ToWorld(const Domain& a_domain, Vec3 a_point) const
	{
		return a_domain.origin + ToPoint(a_point) * kUnitsPerMeter;
	}

	void FluidManager::Update(float a_delta)
	{
		auto        settingsGuard = Settings::Lock();
		const auto& settings = Settings::Get();
		std::vector<Event> events;
		{
			std::scoped_lock guard(_lock);
			events.swap(_pending);
		}
		if (!settings.enabled) {
			if (!_domains.empty() || !_emitters.empty()) {
				Reset();
			}
			HideShapes();
			return;
		}
		for (auto& event : events) {
			Apply(event);
		}
		if (a_delta <= 0.0f) {
			return;
		}
		a_delta = std::min(a_delta, 0.05f);
		ShowShapes(a_delta);
		for (auto it = _loads.begin(); it != _loads.end();) {
			it->second.second += a_delta;
			it = it->second.second > kLoadMemory ? _loads.erase(it) : std::next(it);
		}
		if (_emitters.empty() && _domains.empty()) {
			return;
		}
		_cloneBudget = kClonesPerFrame;
		std::erase_if(_domains, [&](const std::unique_ptr<Domain>& a_domain) {
			if (a_domain->cell && a_domain->cell->IsAttached()) {
				return false;
			}
			if (settings.debugLog) {
				logger::info("semen pool {} closed: its cell unloaded", a_domain->id);
			}
			Release(*a_domain);
			return true;
		});
		const auto start = std::chrono::steady_clock::now();
		for (auto& domain : _domains) {
			try {
				Simulate(*domain, a_delta);
				Expire(*domain, a_delta);
			} catch (const std::exception& error) {
				logger::error("semen pool {} closed: {}", domain->id, error.what());
				domain->particles.clear();
				domain->anchors.clear();
				domain->broken = true;
			}
		}
		std::erase_if(_emitters, [&](Emitter& a_emitter) { return !Step(a_emitter, a_delta); });
		std::erase_if(_reservoirs, [&](Reservoir& a_reservoir) { return !Leak(a_reservoir, a_delta); });
		for (auto& domain : _domains) {
			std::erase_if(domain->anchors, [&](const Fluid::Anchor& a_anchor) {
				return std::ranges::none_of(_emitters, [&](const Emitter& e) { return e.id == a_anchor.owner; }) &&
				       std::ranges::none_of(_reservoirs, [&](const Reservoir& r) { return r.id == a_anchor.owner; });
			});
		}
		const auto middle = std::chrono::steady_clock::now();
		std::erase_if(_domains, [&](const std::unique_ptr<Domain>& a_domain) {
			const bool fed = std::ranges::any_of(_emitters, [&](const Emitter& e) { return e.domain == a_domain->id; }) ||
			                 std::ranges::any_of(_reservoirs, [&](const Reservoir& r) { return r.domain == a_domain->id; });
			if (a_domain->broken || (a_domain->particles.empty() && !fed) || !Attach(*a_domain)) {
				if (settings.debugLog) {
					logger::info("semen pool {} closed after {:.0f}s", a_domain->id, a_domain->age);
				}
				Release(*a_domain);
				return true;
			}
			return false;
		});
		for (auto& domain : _domains) {
			Draw(*domain);
		}

		if (settings.debugLog) {
			const auto end = std::chrono::steady_clock::now();
			_statSimulate += std::chrono::duration<double, std::micro>(middle - start).count();
			_statDraw += std::chrono::duration<double, std::micro>(end - middle).count();
			_statWorst = std::max(_statWorst, std::chrono::duration<double, std::micro>(end - start).count());
			++_statFrames;
			_statTime += a_delta;
			if (_statTime >= 10.0f) {
				for (const auto& domain : _domains) {
					logger::info("semen pool {}: {} particles, {} pooled, {} blobs, {} ropes, {} spinning resting pills", domain->id,
						domain->particles.size(), domain->pooled, domain->shownBlobs, domain->shownRopes, domain->spinning);
					if (!domain->spinSample.empty()) {
						logger::info("semen pool {} spin sample: {}", domain->id, domain->spinSample);
					}
					domain->spinning = 0;
					domain->spinSample.clear();
				}
				logger::info("fluid cost: simulate {:.0f} us, draw {:.0f} us per frame, worst frame {:.0f} us; {} mesh(es) created; {} emitter(s)",
					_statSimulate / std::max(_statFrames, 1), _statDraw / std::max(_statFrames, 1), _statWorst, _statClones, _emitters.size());
				_statWorst = 0.0;
				_statClones = 0;

				_statTime = 0.0f;
				_statSimulate = 0.0;
				_statDraw = 0.0;
				_statFrames = 0;
			}
		}
	}

	std::string TintTexturePath(const std::array<float, 3>& a_colour) { return TintTexture(a_colour); }
}
