#include "volume.h"

#include "player.h"

#include <mmdeviceapi.h>

#include <vector>

using winrt::com_ptr;

namespace {

float ClampUnit(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }

}  // namespace

bool PlayerVolume::Bind(const std::wstring& appKey) {
    control_ = nullptr;
    volume_  = nullptr;
    bound_.clear();
    if (appKey.empty()) return false;

    com_ptr<IMMDeviceEnumerator> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(devices.put()))))
        return false;

    // Candidates: default device first, then every other active render device
    // (the player may be routed to headphones via per-app output settings).
    std::vector<com_ptr<IMMDevice>> candidates;
    std::wstring                    defaultId;

    com_ptr<IMMDevice> def;
    if (SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eMultimedia, def.put()))) {
        LPWSTR id = nullptr;
        if (SUCCEEDED(def->GetId(&id)) && id) {
            defaultId = id;
            CoTaskMemFree(id);
        }
        candidates.push_back(def);
    }

    com_ptr<IMMDeviceCollection> all;
    if (SUCCEEDED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, all.put()))) {
        UINT n = 0;
        all->GetCount(&n);
        for (UINT i = 0; i < n; ++i) {
            com_ptr<IMMDevice> dev;
            if (FAILED(all->Item(i, dev.put()))) continue;

            LPWSTR id        = nullptr;
            bool   isDefault = false;
            if (SUCCEEDED(dev->GetId(&id)) && id) {
                isDefault = !defaultId.empty() && defaultId == id;
                CoTaskMemFree(id);
            }
            if (!isDefault) candidates.push_back(dev);
        }
    }

    // An Active session on any device wins; an idle one is only a fallback.
    for (auto& endpoint : candidates) {
        com_ptr<IAudioSessionManager2> manager;
        if (FAILED(endpoint->Activate(__uuidof(IAudioSessionManager2), CLSCTX_INPROC_SERVER,
                                      nullptr, manager.put_void())))
            continue;

        com_ptr<IAudioSessionEnumerator> sessions;
        if (FAILED(manager->GetSessionEnumerator(sessions.put()))) continue;

        int count = 0;
        if (FAILED(sessions->GetCount(&count))) continue;

        for (int i = 0; i < count; ++i) {
            com_ptr<IAudioSessionControl> session;
            if (FAILED(sessions->GetSession(i, session.put()))) continue;

            auto session2 = session.try_as<IAudioSessionControl2>();
            if (!session2) continue;

            DWORD pid = 0;
            if (FAILED(session2->GetProcessId(&pid)) || pid == 0) continue;
            if (!PlayerManager::ProcessMatches(pid, appKey)) continue;

            AudioSessionState state{};
            if (SUCCEEDED(session->GetState(&state)) && state == AudioSessionStateExpired) continue;

            auto simple = session.try_as<ISimpleAudioVolume>();
            if (!simple) continue;

            if (state == AudioSessionStateActive) {
                control_ = session;
                volume_  = simple;
                bound_   = appKey;
                return true;
            }
            if (!volume_) {
                control_ = session;
                volume_  = simple;
                bound_   = appKey;
            }
        }
    }
    return volume_ != nullptr;
}

bool PlayerVolume::Alive() const {
    if (!control_ || !volume_) return false;

    AudioSessionState state{};
    if (FAILED(control_->GetState(&state)) || state == AudioSessionStateExpired) return false;

    float level = 0.f;
    return SUCCEEDED(volume_->GetMasterVolume(&level));
}

bool PlayerVolume::Ensure(const std::wstring& appKey) {
    if (appKey.empty()) return false;

    if (bound_ == appKey && Alive()) {
        AudioSessionState st{};
        if (SUCCEEDED(control_->GetState(&st)) && st == AudioSessionStateActive) return true;

        // Cached session is idle: playback may have moved to another device.
        // Rebind; if nothing better exists, keep the old one.
        auto oldControl = control_;
        auto oldVolume  = volume_;
        if (Bind(appKey)) return true;
        control_ = oldControl;
        volume_  = oldVolume;
        bound_   = appKey;
        return true;
    }
    return Bind(appKey);
}

float PlayerVolume::Get(const std::wstring& appKey) {
    if (!Ensure(appKey)) return -1.f;

    float level = 0.f;
    if (FAILED(volume_->GetMasterVolume(&level))) return -1.f;

    BOOL muted = FALSE;
    if (SUCCEEDED(volume_->GetMute(&muted)) && muted) return 0.f;
    return ClampUnit(level);
}

float PlayerVolume::Nudge(const std::wstring& appKey, float delta) {
    if (!Ensure(appKey)) return -1.f;

    float level = 0.f;
    if (FAILED(volume_->GetMasterVolume(&level))) return -1.f;

    // Da mutata il livello percepito è zero: alzare deve ripartire da lì,
    // altrimenti il primo scatto riporterebbe il volume di prima tutto insieme.
    BOOL muted = FALSE;
    if (SUCCEEDED(volume_->GetMute(&muted)) && muted) level = 0.f;

    level = ClampUnit(level + delta);
    if (FAILED(volume_->SetMasterVolume(level, nullptr))) return -1.f;
    if (muted && level > 0.f) volume_->SetMute(FALSE, nullptr);
    return level;
}

float PlayerVolume::ToggleMute(const std::wstring& appKey) {
    if (!Ensure(appKey)) return -1.f;

    BOOL muted = FALSE;
    if (FAILED(volume_->GetMute(&muted))) return -1.f;
    if (FAILED(volume_->SetMute(muted ? FALSE : TRUE, nullptr))) return -1.f;
    if (muted) {
        float level = 0.f;
        if (FAILED(volume_->GetMasterVolume(&level))) return -1.f;
        return ClampUnit(level);
    }
    return 0.f;
}
