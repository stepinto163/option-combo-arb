#pragma once
#include <filesystem>
namespace option_arb::runtime {
// 启动期按所选通道加载SDK；只部署动态库即可切换，不链接某一台机器的库地址。
class SdkLibrary final {
  public:
    explicit SdkLibrary(const std::filesystem::path &path);
    ~SdkLibrary();
    SdkLibrary(const SdkLibrary &) = delete;
    SdkLibrary &operator=(const SdkLibrary &) = delete;
    void *symbol(const char *name) const;

  private:
    void *handle_{};
};
} // namespace option_arb::runtime
