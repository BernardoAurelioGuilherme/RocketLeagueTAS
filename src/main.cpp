#ifndef _MSC_VER
#define __pragma(x)
#endif

#include <cstdint>

#ifndef _NODISCARD
#define _NODISCARD [[nodiscard]]
#endif

#include "bakkesmod/plugin/bakkesmodplugin.h"
#include "bakkesmod/plugin/PluginSettingsWindow.h"
#include "bakkesmod/wrappers/GameObject/CarWrapper.h"
#include "bakkesmod/wrappers/GameObject/BallWrapper.h"
#include "bakkesmod/wrappers/canvaswrapper.h"
#include "tas_core.h"
#include "imgui.h"

#include <array>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <string>
#include <vector>

class RocketLeagueTAS final : public BakkesMod::Plugin::BakkesModPlugin,
	public BakkesMod::Plugin::PluginSettingsWindow {
public:
	void onLoad() override {
		RefreshSavedShots();
		cvarManager->registerNotifier("rltas_new", [this](std::vector<std::string> args) {
			if (args.size() < 2) {
				Log("Usage: rltas_new <shot name>");
				return;
			}
			const std::string name = args[1];
			gameWrapper->Execute([this, name](GameWrapper*) { CreateShot(name); });
		}, "Create a new LAN TAS shot", PERMISSION_ALL);

		cvarManager->registerNotifier("rltas_start", [this](std::vector<std::string>) {
			gameWrapper->Execute([this](GameWrapper*) {
				if (!StartAttempt()) {
					Log("Cannot start: create a shot in a LAN match first, or stop the active attempt.");
					return;
				}
				Log(shot_.GetPhase() == rltas::Phase::Playing
					? "Ball restored. Replaying the saved shot; a playback break will begin recording."
					: "Recording the first shot segment.");
			});
		}, "Replay shot and begin an editable recording segment", PERMISSION_ALL);

		cvarManager->registerNotifier("rltas_stop", [this](std::vector<std::string>) {
			gameWrapper->Execute([this](GameWrapper*) {
				StopAttempt();
				Log("Attempt stopped. Use rltas_update to keep the candidate segment.");
			});
		}, "Stop playback or recording", PERMISSION_ALL);

		cvarManager->registerNotifier("rltas_update", [this](std::vector<std::string>) {
			gameWrapper->Execute([this](GameWrapper*) {
				if (!CommitAndSave())
					Log("No stopped candidate segment to update.");
			});
		}, "Commit the last candidate input segment", PERMISSION_ALL);

		cvarManager->registerNotifier("rltas_stopandupdate", [this](std::vector<std::string>) {
			gameWrapper->Execute([this](GameWrapper*) {
				StopAttempt();
				if (!CommitAndSave())
					Log("Attempt stopped; there was no candidate segment to update.");
			});
		}, "Stop and commit the candidate input segment", PERMISSION_ALL);

		gameWrapper->HookEventWithCaller<CarWrapper>(
			"Function TAGame.Car_TA.SetVehicleInput",
			[this](CarWrapper car, void* params, std::string) {
				OnVehicleInput(car, params);
			});
		gameWrapper->HookEventWithCaller<CarWrapper>(
			"Function TAGame.Car_TA.OnHitBall",
			[this](CarWrapper car, void* params, std::string) { OnLocalBallHitPre(car, params); });
		gameWrapper->HookEventWithCallerPost<CarWrapper>(
			"Function TAGame.Car_TA.OnHitBall",
			[this](CarWrapper car, void* params, std::string) { OnLocalBallHitPost(car, params); });
		const std::weak_ptr<int> drawableLifetime = drawableLifetime_;
		gameWrapper->RegisterDrawable([this, drawableLifetime](CanvasWrapper canvas) {
			if (!drawableLifetime.expired())
				DrawAutoPlayTargets(canvas);
		});
	}

	void onUnload() override {
		if (gameWrapper) {
			gameWrapper->UnhookEvent("Function TAGame.Car_TA.SetVehicleInput");
			gameWrapper->UnhookEvent("Function TAGame.Car_TA.OnHitBall");
			RestoreBallSpeedCap();
		}
		drawableLifetime_.reset();
		shot_.Stop();
	}

	void RenderSettings() override {
		ImGui::TextUnformatted("Rocket League LAN TAS");
		ImGui::TextWrapped("Build a shot by replaying saved inputs, recording the next section, then keeping it with Update.");
		ImGui::Separator();

		ImGui::InputText("Shot name", shotName_.data(), shotName_.size());
		if (ImGui::Button("New Shot")) {
			if (shotName_[0] != '\0') {
				const std::string name = shotName_.data();
				gameWrapper->Execute([this, name](GameWrapper*) { CreateShot(name); });
			}
		}
		ImGui::SameLine();
		const std::string shotName = shot_.GetShotName();
		ImGui::Text("%s", shotName.empty()
			? "No shot loaded"
			: shotName.c_str());

		const auto phase = shot_.GetPhase();
		const char* phaseLabel = "Idle";
		switch (phase) {
		case rltas::Phase::Playing: phaseLabel = "Playing"; break;
		case rltas::Phase::Recording: phaseLabel = "Recording"; break;
		case rltas::Phase::Stopped: phaseLabel = "Stopped"; break;
		case rltas::Phase::Idle: default: break;
		}
		ImGui::Text("Status: %s", phaseLabel);
		ImGui::Text("Saved input frames: %zu", shot_.GetSavedFrameCount());
		ImGui::Text("Candidate frames: %zu", shot_.GetCandidateFrameCount());
		ImGui::Text("Ball multiplier points in shot: %zu", shot_.GetSpeedMarkerCount());
		bool autoPlay = autoPlayNearStart_.load();
		if (ImGui::Checkbox("Auto-play when near TAS start", &autoPlay)) {
			autoPlayNearStart_.store(autoPlay);
			autoPlayQueued_.store(false);
			autoPlayTriggered_.store(false);
		}
		float carStartDistance = autoPlayCarDistance_.load();
		if (ImGui::SliderFloat("Car start distance", &carStartDistance, 50.0f, 1200.0f, "%.0f uu"))
			autoPlayCarDistance_.store(carStartDistance);
		float ballStartDistance = autoPlayBallDistance_.load();
		if (ImGui::SliderFloat("Ball start distance", &ballStartDistance, 50.0f, 1200.0f, "%.0f uu"))
			autoPlayBallDistance_.store(ballStartDistance);
		if (autoPlayNearStart_.load()) {
			ImGui::TextUnformatted(autoPlayQueued_.load() ? "Auto-play: starting..." :
				autoPlayTriggered_.load() ? "Auto-play: triggered" : "Auto-play: waiting for start positions");
			ImGui::Text("Current distance — car: %.0f uu, ball: %.0f uu",
				autoPlayCurrentCarDistance_.load(), autoPlayCurrentBallDistance_.load());
		}
		float hitMultiplier = ballHitMultiplier_.load();
		if (ImGui::SliderFloat("Ball hit speed multiplier", &hitMultiplier, 1.0f, 5.0f, "%.1fx")) {
			hitMultiplier = std::round(hitMultiplier * 10.0f) / 10.0f;
			ballHitMultiplier_.store(hitMultiplier);
			const auto phaseAtEdit = shot_.GetPhase();
			if (phaseAtEdit == rltas::Phase::Playing || phaseAtEdit == rltas::Phase::Recording) {
				pendingBallMultiplierValue_.store(hitMultiplier);
				pendingBallMultiplierMarker_.store(true);
			}
			gameWrapper->Execute([this](GameWrapper*) { ApplyBallSpeedCap(); });
		}
		ImGui::TextWrapped("Changing the ball hit multiplier during TAS recording or playback adds a point at the current input frame.");
		if (ImGui::BeginCombo("Saved TAS", selectedShot_.empty() ? "Choose a saved TAS" : selectedShot_.c_str())) {
			for (const auto& file : savedShotFiles_) {
				const std::string label = file.stem().string();
				const bool selected = label == selectedShot_;
				if (ImGui::Selectable(label.c_str(), selected))
					selectedShot_ = label;
				if (selected)
					ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}
		ImGui::SameLine();
		if (ImGui::Button("Load TAS"))
			LoadSelectedShot();
		ImGui::SameLine();
		if (ImGui::Button("Refresh list"))
			RefreshSavedShots();
		bool breakOnInput = breakOnInput_.load();
		if (ImGui::Checkbox("Any controller input starts recording", &breakOnInput))
			breakOnInput_.store(breakOnInput);

		if (ImGui::Button("Play / Record"))
			gameWrapper->Execute([this](GameWrapper*) { StartAttempt(); });
		ImGui::SameLine();
		if (ImGui::Button("Stop"))
			gameWrapper->Execute([this](GameWrapper*) { StopAttempt(); });
		ImGui::SameLine();
		if (ImGui::Button("Update"))
			gameWrapper->Execute([this](GameWrapper*) { CommitAndSave(); });
		if (ImGui::Button("Stop and Update")) {
			gameWrapper->Execute([this](GameWrapper*) {
				StopAttempt();
				CommitAndSave();
			});
		}

		ImGui::Separator();
	}

	std::string GetPluginName() override {
		return "RocketLeagueTAS";
	}

	void SetImGuiContext(uintptr_t context) override {
		ImGui::SetCurrentContext(reinterpret_cast<ImGuiContext*>(context));
	}

private:
	void DrawStartMarker(CanvasWrapper& canvas, const Vector& position, const char* label,
		unsigned char red, unsigned char green, unsigned char blue) {
		const Vector2F screen = canvas.ProjectF(Vector(position.X, position.Y, position.Z + 25.0f));
		const Vector2 size = canvas.GetSize();
		if (screen.X < 20.0f || screen.Y < 20.0f || screen.X > size.X - 20.0f || screen.Y > size.Y - 20.0f)
			return;
		canvas.SetColor(red, green, blue, 240);
		constexpr float radius = 13.0f;
		constexpr int segments = 16;
		for (int i = 0; i < segments; ++i) {
			const float a0 = (2.0f * 3.14159265f * i) / segments;
			const float a1 = (2.0f * 3.14159265f * (i + 1)) / segments;
			canvas.DrawLine(Vector2F{screen.X + std::cos(a0) * radius, screen.Y + std::sin(a0) * radius},
				Vector2F{screen.X + std::cos(a1) * radius, screen.Y + std::sin(a1) * radius}, 2.0f);
		}
		canvas.DrawLine(Vector2F{screen.X - 4.0f, screen.Y}, Vector2F{screen.X + 4.0f, screen.Y}, 2.0f);
		canvas.DrawLine(Vector2F{screen.X, screen.Y - 4.0f}, Vector2F{screen.X, screen.Y + 4.0f}, 2.0f);
		canvas.SetPosition(Vector2F{screen.X + 16.0f, screen.Y - 10.0f});
		canvas.DrawString(label, 1.0f, 1.0f, true);
	}

	void DrawAutoPlayTargets(CanvasWrapper canvas) {
		if (!autoPlayNearStart_.load() || !hasStartSnapshot_ || !gameWrapper || !gameWrapper->IsInGame() ||
			shot_.GetSavedFrameCount() == 0 || shot_.GetPhase() == rltas::Phase::Playing)
			return;
		DrawStartMarker(canvas, carSnapshot_.Location, "CAR START", 60, 220, 255);
		DrawStartMarker(canvas, ballSnapshot_.Location, "BALL START", 255, 200, 60);
	}

	static rltas::InputFrame FromControllerInput(const ControllerInput& input) {
		rltas::InputFrame frame;
		frame.throttle = input.Throttle;
		frame.steer = input.Steer;
		frame.pitch = input.Pitch;
		frame.yaw = input.Yaw;
		frame.roll = input.Roll;
		frame.dodgeForward = input.DodgeForward;
		frame.dodgeStrafe = input.DodgeStrafe;
		frame.handbrake = input.Handbrake != 0;
		frame.jump = input.Jump != 0;
		frame.boost = input.ActivateBoost != 0;
		frame.holdingBoost = input.HoldingBoost != 0;
		frame.jumped = input.Jumped != 0;
		return frame;
	}

	static ControllerInput ToControllerInput(const rltas::InputFrame& frame) {
		ControllerInput input{};
		input.Throttle = frame.throttle;
		input.Steer = frame.steer;
		input.Pitch = frame.pitch;
		input.Yaw = frame.yaw;
		input.Roll = frame.roll;
		input.DodgeForward = frame.dodgeForward;
		input.DodgeStrafe = frame.dodgeStrafe;
		input.Handbrake = frame.handbrake;
		input.Jump = frame.jump;
		input.ActivateBoost = frame.boost;
		input.HoldingBoost = frame.holdingBoost;
		input.Jumped = frame.jumped;
		return input;
	}

	static bool IsNeutralInput(const rltas::InputFrame& frame) {
		constexpr float deadzone = 0.1f;
		return std::abs(frame.throttle) < deadzone && std::abs(frame.steer) < deadzone &&
			std::abs(frame.pitch) < deadzone && std::abs(frame.yaw) < deadzone &&
			std::abs(frame.roll) < deadzone && std::abs(frame.dodgeForward) < deadzone &&
			std::abs(frame.dodgeStrafe) < deadzone && !frame.handbrake && !frame.jump &&
			!frame.boost && !frame.holdingBoost;
	}

	static bool HasControllerInput(const rltas::InputFrame& frame) {
		return !IsNeutralInput(frame);
	}

	bool StartAttempt() {
		if (!gameWrapper->IsInGame())
			return false;
		const auto phase = shot_.GetPhase();
		if (phase == rltas::Phase::Playing || phase == rltas::Phase::Recording)
			return false;
		BallWrapper ball = gameWrapper->GetGameEventAsServer().GetBall();
		CarWrapper car = gameWrapper->GetLocalCar();
		if (ball.memory_address == 0 || car.memory_address == 0)
			return false;
		CaptureBallSpeedCap(ball);

		if (!hasStartSnapshot_) {
			ballSnapshot_ = ball.GetRBState();
			carSnapshot_ = car.GetRBState();
			hasStartSnapshot_ = true;
		} else {
			RBState ballState = ballSnapshot_;
			RBState carState = carSnapshot_;
			ball.SetPhysicsState(ballState);
			car.SetPhysicsState(carState);
		}
		if (!shot_.Start())
			return false;
		// Retry from the recorded ball-hit multiplier baseline.
		ballHitMultiplier_.store(shotStartBallHitMultiplier_.load());
		pendingBallMultiplierMarker_.store(false);
		ApplyBallSpeedCap();
		breakArmed_.store(false);
		return true;
	}

	void StopAttempt() {
		shot_.Stop();
	}

	void CreateShot(const std::string& name) {
		if (!gameWrapper->IsInGame()) {
			Log("Join the LAN match before creating a shot so its ball start state can be captured.");
			return;
		}
		BallWrapper ball = gameWrapper->GetGameEventAsServer().GetBall();
		CarWrapper car = gameWrapper->GetLocalCar();
		if (ball.memory_address == 0 || car.memory_address == 0) {
			Log("The local car and ball must be available to create a shot.");
			return;
		}
		ballSnapshot_ = ball.GetRBState();
		carSnapshot_ = car.GetRBState();
		shotStartBallHitMultiplier_.store(ballHitMultiplier_.load());
		CaptureBallSpeedCap(ball);
		hasStartSnapshot_ = true;
		rltas::ShotMetadata metadata;
		metadata.name = name;
		shot_.NewShot(std::move(metadata));
		selectedShot_ = name;
		breakArmed_.store(false);
		Log("New shot created with the current car and ball states: " + name);
	}

	std::filesystem::path ShotsDirectory() const {
		return gameWrapper->GetDataFolder() / "RocketLeagueTAS" / "shots";
	}

	static void WritePhysicsState(std::ostream& out, const RBState& state) {
		out << state.Quaternion.X << ' ' << state.Quaternion.Y << ' ' << state.Quaternion.Z << ' ' << state.Quaternion.W << ' '
			<< state.Location.X << ' ' << state.Location.Y << ' ' << state.Location.Z << ' '
			<< state.LinearVelocity.X << ' ' << state.LinearVelocity.Y << ' ' << state.LinearVelocity.Z << ' '
			<< state.AngularVelocity.X << ' ' << state.AngularVelocity.Y << ' ' << state.AngularVelocity.Z << ' '
			<< state.Time << ' ' << state.bSleeping << ' ' << state.bNewData << '\n';
	}

	static bool ReadPhysicsState(std::istream& in, RBState& state) {
		unsigned long sleeping = 0;
		unsigned long newData = 0;
		const bool read = static_cast<bool>(in >> state.Quaternion.X >> state.Quaternion.Y >> state.Quaternion.Z >> state.Quaternion.W
			>> state.Location.X >> state.Location.Y >> state.Location.Z
			>> state.LinearVelocity.X >> state.LinearVelocity.Y >> state.LinearVelocity.Z
			>> state.AngularVelocity.X >> state.AngularVelocity.Y >> state.AngularVelocity.Z
			>> state.Time >> sleeping >> newData);
		state.bSleeping = sleeping != 0;
		state.bNewData = newData != 0;
		return read;
	}

	static void WriteInputFrame(std::ostream& out, const rltas::InputFrame& f) {
		out << f.throttle << ' ' << f.steer << ' ' << f.pitch << ' ' << f.yaw << ' ' << f.roll << ' '
			<< f.dodgeForward << ' ' << f.dodgeStrafe << ' ' << f.handbrake << ' ' << f.jump << ' '
			<< f.boost << ' ' << f.holdingBoost << ' ' << f.jumped << ' '
			<< f.ballMultiplierChange << ' ' << f.ballHitMultiplier << '\n';
	}

	static bool ReadInputFrame(std::istream& in, rltas::InputFrame& f, int version) {
		const bool read = static_cast<bool>(in >> f.throttle >> f.steer >> f.pitch >> f.yaw >> f.roll
			>> f.dodgeForward >> f.dodgeStrafe >> f.handbrake >> f.jump
			>> f.boost >> f.holdingBoost >> f.jumped);
		if (!read) return false;
		// Versions 2 and 3 stored the now-removed flip-reset marker. Consume it
		// so existing shots remain loadable.
		unsigned long legacyFlipMarker = 0;
		if ((version == 2 || version == 3) && !(in >> legacyFlipMarker)) return false;
		if (version >= 3 && version <= 5) {
			// Versions 3–5 stored game-speed markers. Consume but ignore them;
			// game-speed control has been removed from the plugin.
			bool legacySpeedChange = false;
			float legacyGameSpeed = 1.0f;
			if (!(in >> legacySpeedChange >> legacyGameSpeed)) return false;
		}
		if (version >= 6 && !(in >> f.ballMultiplierChange >> f.ballHitMultiplier)) return false;
		return true;
	}

	static std::string SafeShotFilename(const std::string& name) {
		std::string safe;
		for (unsigned char ch : name) {
			if (ch >= 32 && ch != '/' && ch != '\\' && ch != ':' && ch != '*' && ch != '?' &&
				ch != '"' && ch != '<' && ch != '>' && ch != '|')
				safe.push_back(static_cast<char>(ch));
		}
		while (!safe.empty() && (safe.back() == '.' || safe.back() == ' ')) safe.pop_back();
		return safe.empty() ? "Untitled" : safe;
	}

	void RefreshSavedShots() {
		savedShotFiles_.clear();
		std::error_code ec;
		const auto directory = ShotsDirectory();
		std::filesystem::create_directories(directory, ec);
		if (ec)
			return;
		for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
			if (ec) break;
			if (entry.is_regular_file() && entry.path().extension() == ".rltas")
				savedShotFiles_.push_back(entry.path());
		}
	}

	bool CommitAndSave() {
		if (!shot_.Update())
			return false;
		return SaveCurrentShot();
	}

	bool SaveCurrentShot() {
		const std::string name = shot_.GetShotName();
		if (!hasStartSnapshot_ || name.empty())
			return false;
		std::error_code ec;
		const auto directory = ShotsDirectory();
		std::filesystem::create_directories(directory, ec);
		if (ec) {
			Log("Could not create the TAS save folder.");
			return false;
		}
		const auto path = directory / (SafeShotFilename(name) + ".rltas");
		std::ofstream out(path, std::ios::trunc);
		if (!out) {
			Log("Could not save TAS file: " + path.string());
			return false;
		}
		const auto frames = shot_.GetSavedFrames();
		out << "RLTAS 6\n" << std::quoted(name) << '\n'
			<< std::setprecision(std::numeric_limits<float>::max_digits10)
			<< shotStartBallHitMultiplier_.load() << '\n';
		WritePhysicsState(out, carSnapshot_);
		WritePhysicsState(out, ballSnapshot_);
		out << frames.size() << '\n';
		for (const auto& frame : frames) WriteInputFrame(out, frame);
		if (!out) {
			Log("Writing the TAS file failed.");
			return false;
		}
		selectedShot_ = name;
		RefreshSavedShots();
		Log("Saved TAS: " + name);
		return true;
	}

	void LoadSelectedShot() {
		const auto it = std::find_if(savedShotFiles_.begin(), savedShotFiles_.end(), [this](const auto& file) {
			return file.stem().string() == selectedShot_;
		});
		if (it == savedShotFiles_.end()) return;
		std::ifstream in(*it);
		std::string magic;
		int version = 0;
		std::string name;
		RBState carState{}, ballState{};
		std::size_t frameCount = 0;
		float shotStartBallHitMultiplier = 1.0f;
		float legacyShotStartSpeed = 1.0f;
		if (!(in >> magic >> version) || magic != "RLTAS" || version < 1 || version > 6 || !(in >> std::quoted(name)) ||
			(version >= 6 && !(in >> shotStartBallHitMultiplier)) ||
			(version == 5 && !(in >> legacyShotStartSpeed)) ||
			!ReadPhysicsState(in, carState) || !ReadPhysicsState(in, ballState) || !(in >> frameCount) || frameCount > 10000000) {
			Log("That TAS file is invalid or unsupported.");
			return;
		}
		if (!std::isfinite(shotStartBallHitMultiplier) || shotStartBallHitMultiplier < 1.0f || shotStartBallHitMultiplier > 5.0f ||
			!std::isfinite(legacyShotStartSpeed)) {
			Log("That TAS file has an invalid starting multiplier.");
			return;
		}
		std::vector<rltas::InputFrame> frames(frameCount);
		for (auto& frame : frames) {
			if (!ReadInputFrame(in, frame, version)) {
				Log("That TAS file is incomplete or damaged.");
				return;
			}
			if (frame.ballMultiplierChange && (!std::isfinite(frame.ballHitMultiplier) ||
				frame.ballHitMultiplier < 1.0f || frame.ballHitMultiplier > 5.0f)) {
				Log("That TAS file has an invalid ball hit multiplier point.");
				return;
			}
		}
		carSnapshot_ = carState;
		ballSnapshot_ = ballState;
		shotStartBallHitMultiplier_.store(std::clamp(shotStartBallHitMultiplier, 1.0f, 5.0f));
		ballHitMultiplier_.store(shotStartBallHitMultiplier_.load());
		hasStartSnapshot_ = true;
		rltas::ShotMetadata metadata;
		metadata.name = name;
		shot_.LoadShot(std::move(metadata), std::move(frames));
		autoPlayQueued_.store(false);
		autoPlayTriggered_.store(false);
		Log("Loaded TAS: " + name);
	}

	static float Distance(const Vector& a, const Vector& b) {
		const float x = a.X - b.X;
		const float y = a.Y - b.Y;
		const float z = a.Z - b.Z;
		return std::sqrt(x * x + y * y + z * z);
	}

	void CheckAutoPlayStart(CarWrapper car) {
		if (!autoPlayNearStart_.load() || autoPlayTriggered_.load() || autoPlayQueued_.load() ||
			shot_.GetSavedFrameCount() == 0)
			return;
		const auto phase = shot_.GetPhase();
		if (phase == rltas::Phase::Playing || phase == rltas::Phase::Recording ||
			phase == rltas::Phase::Stopped || !hasStartSnapshot_)
			return;
		BallWrapper ball = gameWrapper->GetGameEventAsServer().GetBall();
		if (ball.memory_address == 0)
			return;
		const Vector carPosition = car.GetLocation();
		const Vector ballPosition = ball.GetLocation();
		const float carDistance = Distance(carPosition, carSnapshot_.Location);
		const float ballDistance = Distance(ballPosition, ballSnapshot_.Location);
		autoPlayCurrentCarDistance_.store(carDistance);
		autoPlayCurrentBallDistance_.store(ballDistance);
		if (carDistance > autoPlayCarDistance_.load() || ballDistance > autoPlayBallDistance_.load())
			return;
		bool expected = false;
		if (!autoPlayQueued_.compare_exchange_strong(expected, true))
			return;
		gameWrapper->Execute([this](GameWrapper*) {
			if (!autoPlayNearStart_.load() || shot_.GetSavedFrameCount() == 0 || !StartAttempt()) {
				autoPlayQueued_.store(false);
				return;
			}
			autoPlayTriggered_.store(true);
			autoPlayQueued_.store(false);
			Log("Auto-play triggered: restored the TAS car and ball start states.");
		});
	}

	void OnVehicleInput(CarWrapper car, void* params) {
		if (!params || !gameWrapper->IsInGame())
			return;

		const CarWrapper localCar = gameWrapper->GetLocalCar();
		if (localCar.memory_address == 0 || car.memory_address != localCar.memory_address)
			return;
		CheckAutoPlayStart(car);
		auto* controllerInput = static_cast<ControllerInput*>(params);
		rltas::InputFrame liveInput = FromControllerInput(*controllerInput);
		const auto phaseBeforeInput = shot_.GetPhase();
		const bool isPlaying = phaseBeforeInput == rltas::Phase::Playing;
		const bool insertBallMultiplierPoint = pendingBallMultiplierMarker_.exchange(false);
		const float markedBallMultiplier = pendingBallMultiplierValue_.load();
		bool breakPlayback = false;
		if (isPlaying && breakOnInput_.load()) {
			if (!breakArmed_.load()) {
				if (IsNeutralInput(liveInput))
					breakArmed_.store(true);
			} else {
				breakPlayback = HasControllerInput(liveInput);
			}
		}

		bool savedBallMultiplierPoint = false;
		const rltas::InputFrame output = shot_.ProcessInput(
			liveInput, breakPlayback, insertBallMultiplierPoint, markedBallMultiplier, &savedBallMultiplierPoint);
		if (savedBallMultiplierPoint)
			SaveCurrentShot();
		if (output.ballMultiplierChange) {
			ballHitMultiplier_.store(output.ballHitMultiplier);
			ApplyBallSpeedCap();
			Log("Applying TAS ball hit multiplier: " + std::to_string(output.ballHitMultiplier) + "x");
		}
		*controllerInput = ToControllerInput(output);

	}

	struct CarHitBallParams {
		std::uintptr_t ball;
	};

	BallWrapper GetHitBall(void* params) {
		if (!params)
			return BallWrapper(0);
		auto* hitParams = static_cast<CarHitBallParams*>(params);
		return BallWrapper(hitParams->ball);
	}

	void OnLocalBallHitPre(CarWrapper car, void* params) {
		const CarWrapper localCar = gameWrapper->GetLocalCar();
		if (localCar.memory_address == 0 || car.memory_address != localCar.memory_address)
			return;
		pendingLocalBallHit_ = false;
		BallWrapper ball = GetHitBall(params);
		if (ball.memory_address == 0)
			return;
		CaptureBallSpeedCap(ball);
		// Raise the speed cap before collision resolution so the game's normal
		// collision step does not clamp away the extra velocity first.
		ApplyBallSpeedCap();
		pendingHitBallAddress_ = ball.memory_address;
		ballVelocityBeforeHit_ = ball.GetVelocity();
		pendingLocalBallHit_ = true;
	}

	void OnLocalBallHitPost(CarWrapper car, void* params) {
		if (!pendingLocalBallHit_)
			return;
		const CarWrapper localCar = gameWrapper->GetLocalCar();
		if (localCar.memory_address == 0 || car.memory_address != localCar.memory_address) {
			pendingLocalBallHit_ = false;
			return;
		}
		BallWrapper ball = GetHitBall(params);
		if (ball.memory_address == 0 || ball.memory_address != pendingHitBallAddress_) {
			pendingLocalBallHit_ = false;
			return;
		}
		const float multiplier = ballHitMultiplier_.load();
		if (multiplier > 1.0f) {
			const std::uintptr_t ballAddress = ball.memory_address;
			const Vector velocityBeforeHit = ballVelocityBeforeHit_;
			gameWrapper->SetTimeout([this, ballAddress, velocityBeforeHit, multiplier](GameWrapper* gw) {
				if (!gw->IsInGame())
					return;
				BallWrapper hitBall(ballAddress);
				if (hitBall.memory_address != ballAddress)
					return;
				const Vector afterHit = hitBall.GetVelocity();
				const Vector hitDelta(afterHit.X - velocityBeforeHit.X,
					afterHit.Y - velocityBeforeHit.Y,
					afterHit.Z - velocityBeforeHit.Z);
				const Vector boostedVelocity(velocityBeforeHit.X + hitDelta.X * multiplier,
					velocityBeforeHit.Y + hitDelta.Y * multiplier,
					velocityBeforeHit.Z + hitDelta.Z * multiplier);
				ApplyBallSpeedCap();
				hitBall.SetVelocity(boostedVelocity);
			}, 0.01f);
		}
		pendingLocalBallHit_ = false;
	}

	void CaptureBallSpeedCap(BallWrapper& ball) {
		if (ball.memory_address == 0 ||
			(hasBaseBallMaxSpeed_ && baseBallMaxSpeedBallAddress_ == ball.memory_address))
			return;
		baseBallMaxSpeed_ = ball.GetMaxLinearSpeed();
		baseBallMaxSpeedBallAddress_ = ball.memory_address;
		hasBaseBallMaxSpeed_ = true;
	}

	void ApplyBallSpeedCap() {
		if (!hasBaseBallMaxSpeed_ || !gameWrapper || !gameWrapper->IsInGame())
			return;
		BallWrapper ball = gameWrapper->GetGameEventAsServer().GetBall();
		if (ball.memory_address == baseBallMaxSpeedBallAddress_)
			ball.SetMaxLinearSpeed(baseBallMaxSpeed_ * ballHitMultiplier_.load());
	}

	void RestoreBallSpeedCap() {
		if (!hasBaseBallMaxSpeed_ || !gameWrapper || !gameWrapper->IsInGame())
			return;
		BallWrapper ball = gameWrapper->GetGameEventAsServer().GetBall();
		if (ball.memory_address == baseBallMaxSpeedBallAddress_)
			ball.SetMaxLinearSpeed(baseBallMaxSpeed_);
		hasBaseBallMaxSpeed_ = false;
	}

	void Log(const std::string& message) {
		if (cvarManager)
			cvarManager->log("RocketLeagueTAS: " + message);
	}

	rltas::ShotSession shot_;
	RBState carSnapshot_{};
	RBState ballSnapshot_{};
	bool hasStartSnapshot_ = false;
	std::vector<std::filesystem::path> savedShotFiles_;
	std::string selectedShot_;
	std::array<char, 128> shotName_{};
	std::shared_ptr<int> drawableLifetime_ = std::make_shared<int>(0);
	std::atomic<bool> breakOnInput_{true};
	std::atomic<bool> breakArmed_{false};
	std::atomic<bool> autoPlayNearStart_{false};
	std::atomic<bool> autoPlayQueued_{false};
	std::atomic<bool> autoPlayTriggered_{false};
	std::atomic<float> autoPlayCarDistance_{300.0f};
	std::atomic<float> autoPlayBallDistance_{300.0f};
	std::atomic<float> autoPlayCurrentCarDistance_{0.0f};
	std::atomic<float> autoPlayCurrentBallDistance_{0.0f};
	std::atomic<float> shotStartBallHitMultiplier_{1.0f};
	std::atomic<float> pendingBallMultiplierValue_{1.0f};
	std::atomic<float> ballHitMultiplier_{1.0f};
	std::atomic<bool> pendingBallMultiplierMarker_{false};
	Vector ballVelocityBeforeHit_{};
	std::uintptr_t pendingHitBallAddress_ = 0;
	std::uintptr_t baseBallMaxSpeedBallAddress_ = 0;
	float baseBallMaxSpeed_ = 0.0f;
	bool pendingLocalBallHit_ = false;
	bool hasBaseBallMaxSpeed_ = false;
};

BAKKESMOD_PLUGIN(RocketLeagueTAS, "Rocket League LAN TAS", "0.2.0", PLUGINTYPE_FREEPLAY)
