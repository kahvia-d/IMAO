#pragma once
#include <winrt/base.h>

// The host outlives all browser previews and overlay sessions. Keep the
// MTA alive across their worker exits, including the gap between sessions.
// Cached WinRT factories must be released before the last apartment exits,
// never by a worker while another capture may still be using them.
class CaptureApartment final {
public:
    enum class Role { Worker, Host };
    explicit CaptureApartment(Role role = Role::Worker) : role_(role) {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    }
    ~CaptureApartment() {
        if (role_ == Role::Host) winrt::clear_factory_cache();
        winrt::uninit_apartment();
    }
    CaptureApartment(const CaptureApartment&) = delete;
    CaptureApartment& operator=(const CaptureApartment&) = delete;
private:
    Role role_;
};
