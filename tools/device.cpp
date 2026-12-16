#include "model-io/model_loader.h"
#include "model-io/protection.h"
#include <iostream>
#define WIN32_LEAN_AND_MEAN
#include <algorithm>
#include <chrono>
#include <windows.h>
int wmain(int argc, wchar_t **argv)
{
    if (argc < 3)
        return 2;
    std::wstring_view action(argv[1]);
    if (action == L"request" || action == L"request-software")
        return gs::io::export_device_request(argv[2], action == L"request-software") ? 0 : 1;
    if (action == L"trust" || action == L"untrust")
    {
        auto id = gs::io::publisher_fingerprint(argv[2]);
        return (action == L"trust" ? gs::io::import_publisher(argv[2], id)
                                   : gs::io::remove_publisher(id))
                   ? 0
                   : 1;
    }
    if (action == L"import")
        return gs::io::import_license(argv[2]) ? 0 : 1;
    if (action != L"check")
        return 2;
    auto loader = gs::io::make_model_loader();
    gs::SceneHandle first;
    for (int i = 2; i < argc; i++)
    {
        auto start = std::chrono::steady_clock::now();
        auto result = loader->load({argv[i]}, {}, {});
        if (auto err = std::get_if<gs::io::LoadError>(&result))
        {
            std::cerr << int(err->code) << " " << err->diagnostic << "\n";
            return 1;
        }
        auto scene = std::get<gs::SceneHandle>(result);
        std::cout << scene->count << " points "
                  << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                               start)
                         .count()
                  << " ms\n";
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(scene->centerLocal.data(), &info, sizeof(info)) ||
            info.Protect != PAGE_READONLY || info.Type != MEM_MAPPED)
            return 4;
        if (first && !(std::ranges::equal(first->centerLocal, scene->centerLocal) &&
                       std::ranges::equal(first->scale, scene->scale) &&
                       std::ranges::equal(first->rotation, scene->rotation) &&
                       std::ranges::equal(first->opacity, scene->opacity) &&
                       std::ranges::equal(first->rgb0, scene->rgb0) &&
                       std::ranges::equal(first->shRest, scene->shRest)))
            return 3;
        first = scene;
    }
}
