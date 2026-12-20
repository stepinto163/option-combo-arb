#include "option_arb/runtime/sdk_library.hpp"
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif
namespace option_arb::runtime {
SdkLibrary::SdkLibrary(const std::filesystem::path &path) {
#ifdef _WIN32
    handle_ =
        LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
#else
    handle_ = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
    if (!handle_) {
        throw std::runtime_error("SDK加载失败：确认平台、动态库路径及依赖；不会回退为模拟通道");
    }
}
SdkLibrary::~SdkLibrary() {
    // 对象必须晚于API销毁；回调线程完全结束之后才允许卸载代码。
#ifdef _WIN32
    if (handle_) {
        FreeLibrary(static_cast<HMODULE>(handle_));
    }
#else
    if (handle_) {
        dlclose(handle_);
    }
#endif
}
void *SdkLibrary::symbol(const char *name) const {
#ifdef _WIN32
    auto *result = reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(handle_), name));
#else
    auto *result = dlsym(handle_, name);
#endif
    if (!result) {
        throw std::runtime_error("SDK缺少本版所需导出函数；请使用匹配版本的原生SDK");
    }
    return result;
}
} // namespace option_arb::runtime
