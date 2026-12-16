#pragma once
#include <cstdlib>
#include <string_view>

// Set by the launching UI before the host starts. A parked session and its
// children use the same language until the player quits the application.
namespace DisplayLanguage {
inline bool English() {
    static const bool english=[] {
#ifdef _MSC_VER
        char value[6]{};
        size_t size{};
        return getenv_s(&size,value,sizeof(value),"IMAO_UI_LANGUAGE")==0 && size==6 &&
            std::string_view(value)=="en-US";
#else
        const auto* value=std::getenv("IMAO_UI_LANGUAGE");
        return value && std::string_view(value)=="en-US";
#endif
    }();
    return english;
}

template<typename T> inline const T* Choose(const T* chinese, const T* english) {
    return English()?english:chinese;
}
}
