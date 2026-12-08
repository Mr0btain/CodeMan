// The extension host in a build without wasmtime (CODEMAN_WASM=OFF): code extensions don't run, and say so

#include "ext/WasmHost.hpp"

namespace cm {

struct ExtensionHost::Impl {
    ExtensionServices services;
    std::vector<std::string> ids;
};

bool ExtensionHost::available()
{
    return false;
}

std::string ExtensionHost::runtimeVersion()
{
    return {};
}

ExtensionHost::ExtensionHost(ExtensionServices services, ExtensionLimits) : impl_(std::make_shared<Impl>())
{
    impl_->services = std::move(services);
}

ExtensionHost::~ExtensionHost() = default;

void ExtensionHost::start(const std::string& id, std::string)
{
    impl_->ids.push_back(id);
    if (impl_->services.post && impl_->services.stopped)
        impl_->services.post([stopped = impl_->services.stopped, id] {
            stopped(id, "this build of CodeMan can't run code extensions (it was built without WebAssembly support)");
        });
}

void ExtensionHost::runCommand(const std::string&, const std::string&) {}
void ExtensionHost::event(const ExtensionEvent&) {}
void ExtensionHost::stop(const std::string&) {}

ExtensionHost::State ExtensionHost::state(const std::string&) const
{
    return State::Stopped;
}

std::vector<std::string> ExtensionHost::extensions() const
{
    return impl_->ids;
}

} // namespace cm
