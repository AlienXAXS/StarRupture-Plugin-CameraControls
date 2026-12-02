#include "camera_rig.h"
#include "control_probe.h"
#include "fov_override.h"
#include "plugin_config.h"
#include "plugin_helpers.h"
#include "cameracontrols_fields.h"
#include "object_ref.h"

#include "Chimera_classes.hpp"   // UCrHeroComponent input-config binding
#include "Engine_classes.hpp"
#include "UMG_classes.hpp"       // UWidgetBlueprintLibrary::SetInputMode_GameOnly

#include <iterator>
#include <string>

namespace CameraControls::Rig
{
	namespace
	{
		SDK::ACameraActor* g_camera = nullptr;
		bool               g_active = false;

		// Survive ForgetWorldState so Deactivate can still restore the view
		// after it has dropped the camera pointer.
		ObjectRef<SDK::AActor> g_previousTargetAtActivate;

		// The pawn the player controlled when the editor opened. A dead body can
		// outlive a respawn, so the saved target alone cannot tell whether the
		// player is still in the same body.
		ObjectRef<SDK::AActor> g_pawnAtActivate;

		// Where the player was looking the instant the editor was opened.
		// Handing the view target back is not enough on its own: the pawn's
		// control rotation is still whatever it was left at, so without this
		// the player comes back facing a random direction.
		SDK::FRotator g_controlRotationAtActivate{};
		bool          g_haveControlRotation = false;

		// Whether the player controller was already acting as a World Partition
		// streaming source before we forced it on. See Activate().
		bool g_streamingSourceWasEnabled = false;
		bool g_touchedStreamingSource    = false;

		// Restores that found no controller to work through, retried by the
		// Verify calls.
		bool g_deactivatePending = false;
		bool g_inputModePending  = false;

		// --- Input restore ---------------------------------------------------
		//
		// The game's contextual input configs that an alive, on-foot player has
		// applied, in the order they are applied. Restoring these is what gives the
		// player their keys back after the editor has closed.
		//
		// Both are needed and neither is optional:
		//   OnlyMovement    -- move, look, jump, crouch, sprint
		//   BasePlayerAlive -- weapons, tools, menus, interaction
		//
		// The list is exact, and getting there took three wrong answers worth
		// recording, because each is a plausible thing to try again:
		//
		//   * Binding *every* config the component knows about is worse than the bug.
		//     Building, Zipline and Drone come back at higher priority than the base
		//     set and override unrelated keys -- `BuildConfirm/LeftMouseButton`
		//     replaced `WeaponPrimaryFire/LeftMouseButton`, so left click placed a
		//     building instead of firing; `Reload/R`, `WeaponADS/RightMouseButton`,
		//     `Dash/LeftAlt`, `OpenMapMenu/M` and `Flashlight/T` vanished; 73 mappings
		//     came back as 91; and a higher-priority context supplying its own
		//     `LookMouse/Mouse2D` changed the mouse sensitivity. A restore that puts
		//     back more than it took is not a restore.
		//
		//   * Binding only `BasePlayerAlive` restored 60 of the 73. The missing 13 were
		//     exactly Move, LookMouse, Jump, Crouch and Sprint -- locomotion, which
		//     lives in `OnlyMovement`. Found by diffing the restored live set against a
		//     known-good one; the count alone only said "still short".
		//
		//   * Re-applying the contexts recorded from
		//     `UEnhancedPlayerInput::AppliedInputContextData` would be the exact
		//     repair, and it is unreachable: handing a context back needs
		//     `IEnhancedInputSubsystemInterface::AddMappingContext`, and calling a
		//     UFunction the SDK declares on an interface class crashes (CLAUDE.md §6).
		constexpr const char* kPlayerInputConfigTags[] = {
			"InputConfig.OnlyMovement",
			"InputConfig.BasePlayerAlive",
		};

		// How many Enhanced Input action mappings the player had before the editor
		// touched anything. The target the restore has to get back to, measured
		// rather than assumed -- it differs between builds and save states, and the
		// only number that means "healthy" is the one this session started with.
		int g_mappingsAtActivate = -1;

		bool BindOneInputConfig(SDK::UCrHeroComponent* hero, const char* wanted, bool logIt);

		// Re-binds every config in kPlayerInputConfigTags. Returns false only if none
		// of them is on this pawn, which is the failure worth reporting.
		bool BindPlayerInputConfigs(SDK::UCrHeroComponent* hero, bool logIt)
		{
			int bound = 0;

			for (const char* tag : kPlayerInputConfigTags)
			{
				if (BindOneInputConfig(hero, tag, logIt))
					++bound;
			}

			if (logIt && bound != static_cast<int>(std::size(kPlayerInputConfigTags)))
			{
				LOG_ERROR("Rig: only %d of %zu player input configs could be re-bound -- some "
				          "keys will stay dead. The tags this pawn does have are logged above; "
				          "if the game has renamed them, kPlayerInputConfigTags in "
				          "camera_rig.cpp is the list to update.",
				          bound, std::size(kPlayerInputConfigTags));
			}

			return bound > 0;
		}

		// Unbinds then re-binds a single tag by name. Returns false if the pawn has no
		// contextual config with that tag.
		bool BindOneInputConfig(SDK::UCrHeroComponent* hero, const char* wanted, bool logIt)
		{
			auto* bindings = CameraControlsFields::ContextualInputBindings.In(hero);
			if (!bindings)
			{
				if (logIt)
					LOG_WARN("Rig: the pawn's contextual input bindings are not available on this build");
				return false;
			}

			for (int i = 0; i < bindings->Num(); ++i)
			{
				if (!bindings->IsValidIndex(i))
					continue;

				const SDK::FGameplayTag tag = (*bindings)[i].Key();
				if (tag.TagName.ToString() != wanted)
					continue;

				if (logIt)
					LOG_INFO("Rig: re-binding player input config '%s' (unbind, then bind)",
					         wanted);

				// UNBIND FIRST. This is not belt-and-braces, it is the difference
				// between working and doing nothing at all.
				//
				// `UCrHeroComponent::BindContextualMapping` (0x1476E2F50) ends with
				//
				//     if (!ContextualConfig || v41 != -1) return;
				//
				// where v41 is the tag's index in the component's own
				// `ContextualBindingHandles` map. So binding a tag that is already
				// recorded there returns immediately, having done nothing.
				//
				// That is exactly our situation: whatever strips the player's mappings
				// when the view target moves leaves the *handle* behind, so the config
				// still counts as bound while none of its keys are mapped. Binding it
				// again was a guaranteed no-op -- and it is why binding all eight tags
				// looked like it worked: the other seven were genuinely unbound and did
				// get added, which is where the extra mappings and the wrong sensitivity
				// came from, while the one that mattered was skipped in silence.
				//
				// Unbinding clears the handle so the bind can actually run. Removing
				// mapping contexts that are no longer applied is a no-op in Enhanced
				// Input, so this is safe even when the config really was intact.
				hero->UnbindContextualMapping(tag);
				hero->BindContextualMapping(tag);
				return true;
			}

			if (logIt)
			{
				LOG_WARN("Rig: input config tag '%s' is not one of this pawn's %d contextual "
				         "configs", wanted, bindings->Num());
			}

			return false;
		}

		// About two seconds at 60fps. Generous on purpose: the removal we are racing
		// is deferred by the engine and the game may take several frames to settle.
		constexpr int kInputVerifyTicks = 120;

		// ...but only re-attempt every so often within that window. Each attempt is an
		// unbind followed by a bind, which tears the whole config down and rebuilds it;
		// doing that 60 times a second would be a lot of churn in the game's input
		// state for no extra chance of success. Every 15 ticks gives eight tries across
		// the window, and the race being caught is a matter of a frame or two.
		constexpr int kInputRetryInterval = 15;

		int  g_inputVerifyTicks = 0;
		bool g_inputVerifyLogged = false;

		SDK::UWorld* GetWorld()
		{
			try { return PluginSdkRuntime::GetWorld(); }
			catch (...) { return nullptr; }
		}

		SDK::APlayerController* GetLocalController(SDK::UWorld* world)
		{
			if (!world) return nullptr;
			try { return SDK::UGameplayStatics::GetPlayerController(world, 0); }
			catch (...) { return nullptr; }
		}

		SDK::FVector ToSDK(const Vec3& v)  { return SDK::FVector(v.x, v.y, v.z); }

		SDK::FRotator ToSDK(const Rot& r)
		{
			SDK::FRotator out{};
			out.Pitch = r.pitch;
			out.Yaw   = r.yaw;
			out.Roll  = r.roll;
			return out;
		}

		SDK::FTransform IdentityAt(const Vec3& location)
		{
			SDK::FTransform t{};
			t.Rotation    = SDK::FQuat{ 0.0, 0.0, 0.0, 1.0 };
			t.Translation = ToSDK(location);
			t.Scale3D     = SDK::FVector(1.0, 1.0, 1.0);
			return t;
		}

		// Depth of field, via the camera component's own post-process settings.
		//
		// Unlike FOV, this route works: `ULocalPlayer::GetViewPoint` copies the
		// camera cache's whole `FPostProcessSettings` into the view info verbatim
		// (`FPostProcessSettings::operator=` at 0x144CA5052) and
		// `AAuPlayerCameraManager::UpdateViewTarget` only ever writes `POV.FOV`, so
		// nothing between our component and the scene view touches these. The
		// camera's settings are also applied *after* post-process volumes, so a
		// volume in the level cannot win against them.
		//
		// Only the two fields the editor animates are overridden. Everything else --
		// sensor width, blade count, the game's whole look -- is deliberately left
		// alone: an override bit we set is a decision taken away from the game's
		// artists, and `DepthOfFieldSensorWidth` in particular changes how strong
		// the blur reads for a *given* f-stop, so overriding it would make the
		// aperture number mean something different here than it does in the game.
		void ApplyDepthOfField(SDK::UCameraComponent* camera, const CameraPose& pose)
		{
			SDK::FPostProcessSettings& pp = camera->PostProcessSettings;

			if (!pose.depthOfField)
			{
				// Clearing the override bits hands the look back to whatever the
				// game and its volumes were doing, which is what "off" has to mean.
				pp.bOverride_DepthOfFieldFocalDistance = 0;
				pp.bOverride_DepthOfFieldFstop         = 0;
				return;
			}

			// The blend weight gates the whole block; an ACameraActor ships with 1,
			// but it is Interp'd and therefore something the engine may touch.
			camera->PostProcessBlendWeight = 1.0f;

			pp.bOverride_DepthOfFieldFocalDistance = 1;
			pp.DepthOfFieldFocalDistance = Clamp(pose.focusDistance, 1.0f, 1000000.0f);

			pp.bOverride_DepthOfFieldFstop = 1;
			pp.DepthOfFieldFstop = Clamp(pose.aperture, 0.5f, 32.0f);
		}

		// Drops the camera actor without touching the input-restore state.
		//
		// The distinction matters: `Deactivate` runs *before* the input restore in the
		// teardown, so if it cleared the recorded mapping count and context list there
		// would be nothing left to restore to and the watchdog would never fire.
		// `ForgetWorldState` clears both because it is for world teardown, where the
		// contexts and the pawn are going away together.
		void DropCameraPointers()
		{
			g_camera = nullptr;
			g_active = false;
		}
	}

	bool IsActive() { return g_active && g_camera != nullptr; }

	void ForgetWorldState()
	{
		DropCameraPointers();
		FovOverride::ForgetWorldState();

		// Disarm the input watchdog too. On a world teardown the pawn, its hero
		// component and the mapping contexts are all going away, and re-binding
		// through them would fault.
		g_inputVerifyTicks   = 0;
		g_mappingsAtActivate = -1;

		// Nothing left to hand back to.
		g_deactivatePending        = false;
		g_inputModePending         = false;
		g_previousTargetAtActivate.Reset();
		g_pawnAtActivate.Reset();
		g_haveControlRotation      = false;
		g_touchedStreamingSource   = false;
	}

	bool FovIsLive() { return FovOverride::IsEngaged(); }

	bool GetPlayerViewpoint(CameraPose& outPose)
	{
		try
		{
			SDK::UWorld* world = GetWorld();
			SDK::APlayerController* pc = GetLocalController(world);
			if (!pc)
				return false;

			SDK::FVector  location{};
			SDK::FRotator rotation{};
			pc->GetPlayerViewPoint(&location, &rotation);

			outPose.location = Vec3{ location.X, location.Y, location.Z };
			outPose.rotation = Rot{ rotation.Pitch, rotation.Yaw, rotation.Roll };
			outPose.fov      = pc->PlayerCameraManager ? pc->PlayerCameraManager->GetFOVAngle() : 90.0f;

			// A zero/absurd FOV means the camera manager was not ready; fall back
			// to something sane rather than spawning a degenerate view.
			if (outPose.fov < 5.0f || outPose.fov > 175.0f)
				outPose.fov = 90.0f;

			return true;
		}
		catch (...)
		{
			LOG_WARN("Rig: GetPlayerViewpoint threw");
			return false;
		}
	}

	bool ProjectToScreen(const Vec3& world, float scaleX, float scaleY,
	                     float& outX, float& outY)
	{
		try
		{
			SDK::APlayerController* pc = GetLocalController(GetWorld());
			if (!pc)
				return false;

			SDK::FVector2D screen{};

			// bPlayerViewportRelative = TRUE, then scaled -- and the reason is the
			// whole bug this function exists to work around.
			//
			// Writing ULocalPlayer::Origin/Size moves the rectangle the engine
			// *projects* into, and it does not move the rectangle the engine
			// *renders* into: the scene still fills the whole window, and
			// `viewport_fit`'s "squeeze" is really our own matte cropping a
			// full-screen picture. Measured, not guessed -- the engine reported a
			// 1459x820 view rect inside a 1920x1080 window while every gizmo was
			// still landing at its full-window position.
			//
			// So the absolute answer is wrong by construction: it is offset by the
			// sub-rect's origin and scaled by its size. The viewport-relative
			// answer is a clean fraction of the engine's rect, which the caller
			// rescales to the window the picture is actually in. With no squeeze
			// the scale is 1 and this is an identity.
			const SDK::FVector location(world.x, world.y, world.z);
			if (!pc->ProjectWorldLocationToScreen(location, &screen, true))
				return false;   // behind the camera, or no projection data yet

			outX = static_cast<float>(screen.X) * scaleX;
			outY = static_cast<float>(screen.Y) * scaleY;
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	bool MeasureViewRect(const CameraPose& view, float& outX, float& outY,
	                     float& outW, float& outH)
	{
		try
		{
			SDK::APlayerController* pc = GetLocalController(GetWorld());
			if (!pc)
				return false;

			// A point straight down the camera's forward axis lands on the exact
			// centre of the view rectangle, so its two projections carry the whole
			// rectangle between them:
			//
			//   ProjectWorldToScreen returns  Min + normalised * Size
			//   ...and the relative form is   normalised * Size
			//
			// At the centre, normalised is (0.5, 0.5). So absolute - relative is
			// Min, and relative * 2 is Size. The engine's own rectangle, measured
			// rather than assumed -- which is the only way to tell a projection
			// that disagrees with us from a composite that ignores us both.
			const Vec3 ahead = view.location + ForwardVector(view.rotation) * 1000.0;
			const SDK::FVector location(ahead.x, ahead.y, ahead.z);

			SDK::FVector2D absolute{};
			SDK::FVector2D relative{};

			if (!pc->ProjectWorldLocationToScreen(location, &absolute, false) ||
			    !pc->ProjectWorldLocationToScreen(location, &relative, true))
				return false;

			outX = static_cast<float>(absolute.X - relative.X);
			outY = static_cast<float>(absolute.Y - relative.Y);
			outW = static_cast<float>(relative.X * 2.0);
			outH = static_cast<float>(relative.Y * 2.0);
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	bool Activate(const CameraPose& startPose)
	{
		if (IsActive())
			return true;

		// An unfinished restore still owns the saved values.
		if (g_deactivatePending)
		{
			Deactivate();
			if (g_deactivatePending)
				return false;
		}
		g_inputModePending = false;

		try
		{
			SDK::UWorld* world = GetWorld();
			SDK::APlayerController* pc = GetLocalController(world);
			if (!world || !pc)
			{
				LOG_WARN("Rig: cannot activate -- no world or player controller");
				return false;
			}

			SDK::UClass* cameraClass = SDK::ACameraActor::StaticClass();
			if (!cameraClass)
			{
				LOG_ERROR("Rig: ACameraActor::StaticClass() returned null");
				return false;
			}

			const SDK::FTransform spawnTransform = IdentityAt(startPose.location);

			// AlwaysSpawn: the shot often starts inside geometry (a wall, a
			// machine), and a camera has no collision worth respecting anyway.
			SDK::AActor* spawned = SDK::UGameplayStatics::BeginDeferredActorSpawnFromClass(
				world,
				cameraClass,
				spawnTransform,
				SDK::ESpawnActorCollisionHandlingMethod::AlwaysSpawn,
				nullptr,
				SDK::ESpawnActorScaleMethod::MultiplyWithRoot);

			if (!spawned)
			{
				LOG_ERROR("Rig: BeginDeferredActorSpawnFromClass returned null");
				return false;
			}

			SDK::UGameplayStatics::FinishSpawningActor(
				spawned, spawnTransform, SDK::ESpawnActorScaleMethod::MultiplyWithRoot);

			g_camera = static_cast<SDK::ACameraActor*>(spawned);
			LOG_DEBUG("Rig: camera actor spawned at %p", static_cast<void*>(spawned));

			// ACameraActor ships with aspect-ratio constraint on and a 16:9
			// AspectRatio, which makes the engine letterbox the scene inside
			// the viewport and derive the vertical FOV from 1.7778 rather than
			// from the actual view rectangle. On anything that is not exactly
			// 16:9 that both crops the shot and breaks every world-to-screen
			// calculation the editor does. We want the viewport's own shape.
			if (g_camera->CameraComponent)
			{
				LOG_DEBUG("Rig: camera component fov %.1f aspect %.3f constrain %d",
				          g_camera->CameraComponent->FieldOfView,
				          g_camera->CameraComponent->AspectRatio,
				          g_camera->CameraComponent->bConstrainAspectRatio ? 1 : 0);

				g_camera->CameraComponent->bConstrainAspectRatio = 0;
			}

			// Remember what the player was looking through so ExitEditor can put
			// it back -- normally the pawn, but not necessarily (drone, vehicle).
			g_previousTargetAtActivate.Set(pc->GetViewTarget());
			g_pawnAtActivate.Set(static_cast<SDK::AActor*>(pc->Pawn));
			g_controlRotationAtActivate = pc->GetControlRotation();
			g_haveControlRotation       = true;

			LOG_DEBUG("Rig: previous view target %p, control rotation pitch %.1f yaw %.1f roll %.1f",
			          static_cast<void*>(g_previousTargetAtActivate.Get()),
			          g_controlRotationAtActivate.Pitch,
			          g_controlRotationAtActivate.Yaw,
			          g_controlRotationAtActivate.Roll);

			// A World Partition world streams around a *source*, and a UE player
			// controller is one -- it reports its position from
			// GetStreamingSourceLocationAndRotation, which is GetPlayerViewPoint,
			// which follows the view target. Handing the view target to our camera
			// actor therefore makes the shot itself pull the world in, and the
			// player's body does not have to be towed along to do the streaming.
			//
			// Force it on rather than trusting the engine default, and log what it
			// was: if this reads "off", the game streams from something else
			// (the pawn's own component, most likely) and leaving the body parked
			// at home will show holes in the distance. That one log line is what
			// tells us which of the two safeguard modes this build needs.
			// Recorded before the view target moves, because moving it is what makes
			// the game strip the player's mappings. This is the number the restore has
			// to reach again.
			g_mappingsAtActivate = Probe::ActionMappingCount();
			LOG_DEBUG("Rig: %d input mapping(s) before taking the view target",
			          g_mappingsAtActivate);

			g_streamingSourceWasEnabled = pc->bEnableStreamingSource != 0;
			g_touchedStreamingSource    = true;
			pc->bEnableStreamingSource  = 1;

			LOG_DEBUG("Rig: player controller streaming source was %s -- forcing it on",
			          g_streamingSourceWasEnabled ? "on" : "off");

			ApplyPose(startPose);

			// Cut, not blend: the editor camera is seeded from the player's own
			// viewpoint, so a blend would just be a visible nudge to nowhere.
			pc->SetViewTargetWithBlend(
				g_camera, 0.0f,
				SDK::EViewTargetBlendFunction::VTBlend_Linear, 0.0f, false);

			g_active = true;

			// Deliberately the *last* thing, after `g_active`, and this ordering is
			// load-bearing. Engaging the FOV override writes a field on the game's
			// camera manager that outlives our camera actor, and the only thing that
			// puts it back is `Deactivate` -- which returns early unless `g_active`.
			// Arming it any earlier means a throw in between leaves the player's FOV
			// bent with the snapshot thrown away, and nothing in the session able to
			// restore it. The first pose above therefore renders at the game's own
			// FOV, which is what `startPose` was read from anyway.
			//
			// A failure here is not fatal: the camera flies either way, it just
			// cannot zoom, and `State::fovLive` is how the UI says so.
			FovOverride::Engage();

			LOG_INFO("Rig: camera actor spawned and view target acquired");
			return true;
		}
		catch (const std::exception& e)
		{
			LOG_ERROR("Rig: Activate threw: %s", e.what());
			ForgetWorldState();
			return false;
		}
		catch (...)
		{
			LOG_ERROR("Rig: Activate threw an unknown exception");
			ForgetWorldState();
			return false;
		}
	}

	void Deactivate()
	{
		if (!g_active && !g_camera && !g_touchedStreamingSource && !FovOverride::IsEngaged())
			return;

		SDK::ACameraActor* camera = g_camera;

		// Drop our own pointers up front. Whatever happens below, the tick must
		// never come back to this actor -- and doing it at the end would be
		// skipped entirely if one of the calls faulted rather than threw (an
		// access violation is not a C++ exception).
		//
		// Camera pointers only: the input-restore state has to survive, because
		// RestorePlayerInputConfigs runs after this and needs it.
		DropCameraPointers();

		// Hand the game's own FOV back before anything else: it is the one thing we
		// changed that survives the camera actor being destroyed, so leaving it
		// written would follow the player out of the editor.
		FovOverride::Release();

		bool pending = false;

		try
		{
			SDK::UWorld* world = GetWorld();
			SDK::APlayerController* pc = GetLocalController(world);

			SDK::AActor* remembered = g_previousTargetAtActivate.Get();

			if (!pc || (!remembered && !pc->Pawn))
			{
				pending = true;
			}
			else
			{
				if (g_touchedStreamingSource)
				{
					pc->bEnableStreamingSource = g_streamingSourceWasEnabled ? 1 : 0;
					LOG_DEBUG("Rig: streaming source restored to %s",
					          g_streamingSourceWasEnabled ? "on" : "off");
				}

				// Prefer the remembered target, but use the current pawn if the
				// player changed bodies while the editor was open (the old body
				// may still exist, dead).
				SDK::AActor* pawn = static_cast<SDK::AActor*>(pc->Pawn);
				const bool pawnChanged = pawn && pawn != g_pawnAtActivate.Get();
				const bool useRemembered = remembered && !pawnChanged;
				SDK::AActor* restore = useRemembered ? remembered : pawn;

				LOG_DEBUG("Rig: restoring view target to %p (remembered %p, pawn %p)",
				          static_cast<void*>(restore),
				          static_cast<void*>(remembered),
				          static_cast<void*>(pc->Pawn));

				{
					pc->SetViewTargetWithBlend(
						restore, 0.0f,
						SDK::EViewTargetBlendFunction::VTBlend_Linear, 0.0f, false);

					// Put the aim back after the view target, not before -- the
					// camera manager re-reads the control rotation when the
					// target changes, so setting it first is simply discarded.
					// Not onto a respawned body: that aim belongs to the old one.
					if (g_haveControlRotation && useRemembered)
						pc->SetControlRotation(g_controlRotationAtActivate);
				}
			}
		}
		catch (...)
		{
			LOG_WARN("Rig: restoring the view target threw");
		}

		// Destroy last, and only after the view target is no longer this actor.
		try
		{
			if (camera)
				camera->K2_DestroyActor();
		}
		catch (...)
		{
			LOG_WARN("Rig: destroying the camera actor threw -- leaking it");
		}

		// Never kept past this tick; a retry aims at the pawn of that moment.
		g_previousTargetAtActivate.Reset();
		g_pawnAtActivate.Reset();

		if (pending)
		{
			if (!g_deactivatePending)
				LOG_WARN("Rig: no player to hand the view back to yet -- will retry");
			g_deactivatePending = true;
			return;
		}

		g_deactivatePending      = false;
		g_haveControlRotation    = false;
		g_touchedStreamingSource = false;
		LOG_INFO("Rig: camera actor released");
	}

	void VerifyDeactivate()
	{
		if (g_deactivatePending)
		{
			SDK::APlayerController* pc = GetLocalController(GetWorld());
			if (pc && pc->Pawn)
				Deactivate();
		}
		else if (!g_active && FovOverride::IsEngaged())
		{
			FovOverride::Release();
		}
	}

	void RestoreGameInputMode()
	{
		try
		{
			SDK::APlayerController* pc = GetLocalController(GetWorld());
			if (!pc)
			{
				if (!g_inputModePending)
					LOG_WARN("Rig: no player controller to restore the game input mode on "
					         "yet -- will retry");
				g_inputModePending = true;
				return;
			}

			g_inputModePending = false;

			// bFlushInput = true. The flush is wanted, not incidental: see the
			// header on swallowed key releases.
			SDK::UWidgetBlueprintLibrary::SetInputMode_GameOnly(pc, /*bFlushInput=*/true);

			LOG_INFO("Rig: game input mode restored (viewport focus, mouse capture, "
			         "input flushed)");
		}
		catch (...)
		{
			g_inputModePending = false;
			LOG_WARN("Rig: restoring the game input mode threw");
		}
	}

	// Logs the hero component's exclusive and contextual config tags and its
	// default input mappings.
	static void LogHeroInputConfigs(SDK::UCrHeroComponent* hero)
	{
		using namespace CameraControlsFields;

		auto* contextual = ContextualInputBindings.In(hero);
		auto* exclusive  = ExclusiveInputBindings.In(hero);
		auto* defaults   = DefaultInputMappings.In(hero);
		if (!contextual || !exclusive || !defaults)
			return;

		const int contextualCount = contextual->Num();
		const int exclusiveCount  = exclusive->Num();

		LOG_TRACE("Rig: hero component %p -- %d exclusive, %d contextual input configs",
		          static_cast<void*>(hero), exclusiveCount, contextualCount);

		for (int i = 0; i < contextualCount; ++i)
		{
			if (!contextual->IsValidIndex(i))
				continue;

			LOG_TRACE("Rig:   contextual config tag '%s'", (*contextual)[i].Key().TagName.ToString().c_str());
		}

		for (int i = 0; i < exclusiveCount; ++i)
		{
			if (!exclusive->IsValidIndex(i))
				continue;

			LOG_TRACE("Rig:   exclusive config tag '%s'", (*exclusive)[i].Key().TagName.ToString().c_str());
		}

		// The list `InitializePlayerInput` adds, straight from the component.
		//
		// Reported by its stored asset *path*, never by resolving the soft
		// pointer. `TSoftObjectPtr::Get()` in this SDK bottoms out in
		// `GObjects->GetByIndex(ObjectIndex)` with no bounds check and no
		// serial-number validation, so calling it on an entry that was never
		// resolved indexes off the end of the object array and takes the game
		// down. It did exactly that. The asset path is plain FName data sitting
		// next to the weak pointer and is safe to read either way.
		const int defaultCount = defaults->Num();
		LOG_TRACE("Rig: hero component has %d default input mapping(s)", defaultCount);

		for (int i = 0; i < defaultCount; ++i)
		{
			const auto& entry = (*defaults)[i];
			const auto* mapping  = DefaultMappingContext.In(static_cast<const void*>(&entry));
			const auto* priority = DefaultMappingPriority.In(static_cast<const void*>(&entry));
			if (!mapping || !priority)
				continue;

			LOG_TRACE("Rig:   default mapping '%s' priority %d",
			          mapping->ObjectID.AssetPath.AssetName.ToString().c_str(), *priority);
		}
	}

	void RestorePlayerInputConfigs(bool repair)
	{
		try
		{
			SDK::APlayerController* pc = GetLocalController(GetWorld());
			if (!pc || !pc->Pawn)
			{
				LOG_WARN("Rig: cannot restore input configs -- no pawn");
				if (repair)
				{
					// The watchdog binds them once a pawn is there.
					g_inputVerifyTicks  = kInputVerifyTicks;
					g_inputVerifyLogged = false;
				}
				return;
			}

			SDK::UCrHeroComponent* hero =
				SDK::UCrHeroComponent::FindHeroComponent(static_cast<SDK::AActor*>(pc->Pawn));
			if (!hero)
			{
				LOG_WARN("Rig: no UCrHeroComponent on the pawn -- cannot restore input configs");
				return;
			}

			// Log the vocabulary first. Which tags this build even has is half the
			// diagnosis, and it is the only way to know what an unbind is unbinding.
			// Input diagnostics: off with the rest of them when the game moves one
			// of these members.
			if (CameraControlsFields::ControlProbe.On())
				LogHeroInputConfigs(hero);

			if (!repair)
			{
				LOG_TRACE("Rig: not re-adding player input -- RestoreInputConfigs is off");
				return;
			}

			// Re-bind the one player input config named in the ini.
			//
			// The tag is configurable rather than compiled in because it is the last
			// remaining guess in this repair: if the game renames its configs, every
			// available tag is logged right above this line and the fix is an ini edit
			// rather than a rebuild.
			if (!BindPlayerInputConfigs(hero, /*logIt=*/true))
				return;

			// Arm the watchdog. Whatever this call achieved, a removal already in
			// flight can undo it a frame from now, and only re-checking catches that.
			g_inputVerifyTicks  = kInputVerifyTicks;
			g_inputVerifyLogged = false;
		}
		catch (...)
		{
			LOG_WARN("Rig: restoring the player input configs threw");
		}
	}

	void VerifyInputRestore()
	{
		if (g_inputModePending)
			RestoreGameInputMode();

		if (g_inputVerifyTicks <= 0)
			return;

		// Nothing to compare against means nothing to verify. Better to do nothing
		// than to re-bind on a guess and risk duplicating mappings.
		if (g_mappingsAtActivate <= 0)
		{
			g_inputVerifyTicks = 0;
			return;
		}

		// Wait for a pawn without spending the retry budget.
		SDK::APlayerController* owner = GetLocalController(GetWorld());
		if (!owner || !owner->Pawn)
			return;

		--g_inputVerifyTicks;

		const int live = Probe::ActionMappingCount();
		if (live < 0)
			return;   // unreadable this tick; try again

		if (live >= g_mappingsAtActivate)
		{
			if (!g_inputVerifyLogged)
			{
				g_inputVerifyLogged = true;
				LOG_INFO("Rig: input mappings settled at %d (had %d before the editor) after "
				         "%d tick(s)", live, g_mappingsAtActivate,
				         kInputVerifyTicks - g_inputVerifyTicks);

				// More mappings than we started with means the re-bind added a
				// context that was still applied, so some actions are now bound
				// twice. A doubled look binding consumes the frame's mouse delta
				// twice, which is felt as the sensitivity being wrong rather than
				// seen as anything obviously broken -- so it is worth saying out
				// loud rather than leaving as a number nobody compares.
				if (live > g_mappingsAtActivate)
					LOG_WARN("Rig: input set is %d mapping(s) LARGER than before the editor "
					         "(%d vs %d) -- duplicated bindings are likely, and a doubled "
					         "look or move action applies its input twice.",
					         live - g_mappingsAtActivate, live, g_mappingsAtActivate);
			}
			g_inputVerifyTicks = 0;
			return;
		}

		// Still short. Re-bind and keep watching -- but not on every single tick.
		if (g_inputVerifyTicks % kInputRetryInterval != 0)
			return;

		try
		{
			SDK::APlayerController* pc = GetLocalController(GetWorld());
			if (!pc)
				return;

			if (!pc->Pawn)
				return;

			SDK::UCrHeroComponent* hero =
				SDK::UCrHeroComponent::FindHeroComponent(static_cast<SDK::AActor*>(pc->Pawn));
			if (!hero)
				return;

			// Silent: this runs at 60Hz and a stubborn case would bury the log. The
			// settled/gave-up lines around it are the ones worth reading.
			BindPlayerInputConfigs(hero, /*logIt=*/false);
		}
		catch (...)
		{
			// Per-tick path. Say nothing, try again.
		}

		if (g_inputVerifyTicks == 0)
			LOG_ERROR("Rig: gave up restoring the player's input mappings -- %d live, %d "
			          "expected. Movement keys are probably still dead; re-opening and "
			          "closing the editor will retry.",
			          live, g_mappingsAtActivate);
	}

	void ApplyPose(const CameraPose& pose)
	{
		if (!g_camera)
			return;

		try
		{
			SDK::FHitResult hit{};
			g_camera->K2_SetActorLocationAndRotation(
				ToSDK(pose.location), ToSDK(pose.rotation),
				/*bSweep=*/false, &hit, /*bTeleport=*/true);

			// Kept even though the game overwrites it a call later: it is what a
			// camera actor is *supposed* to answer with, it is what the projection
			// falls back to if the override ever cannot arm, and it costs one
			// setter. FovOverride is what actually puts the angle on screen -- see
			// its header for why this line alone was doing nothing at all.
			if (g_camera->CameraComponent)
			{
				g_camera->CameraComponent->SetFieldOfView(Clamp(pose.fov, 5.0f, 170.0f));
				ApplyDepthOfField(g_camera->CameraComponent, pose);
			}

			FovOverride::Apply(pose.fov);
		}
		catch (...)
		{
			// A pose apply failing usually means the actor was GC'd out from
			// under us; drop it so the next tick re-activates cleanly. Camera
			// pointers only -- the input snapshot is still the record of what the
			// player had, and losing it here would lose the restore with it.
			LOG_WARN("Rig: ApplyPose threw -- releasing camera actor");
			DropCameraPointers();
		}
	}
}
