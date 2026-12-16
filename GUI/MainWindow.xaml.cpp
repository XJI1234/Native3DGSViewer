#include "pch.h"
#include "MainWindow.xaml.h"
#include "app_log.h"
#include "model-io/protection.h"
#if __has_include("MainWindow.xaml.g.hpp")
#include "MainWindow.xaml.g.hpp"
#elif __has_include("MainWindow.xaml.g.hpp.backup")
// The WinUI XAML target moves the second-pass generated implementation to .backup.
#include "MainWindow.xaml.g.hpp.backup"
#else
#include "MainWindow.xaml.bootstrap.h"
#endif

#include <commctrl.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <microsoft.ui.xaml.media.dxinterop.h>
#include <microsoft.ui.xaml.window.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>

#include <algorithm>
#include <cmath>
#include <thread>

namespace winrt::Native3DGSViewer::implementation
{
namespace
{
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
std::jthread shutdown_thread;

void log_render_error(std::string_view event, const gs::render::RenderError &error,
                      gs::engine::RequestId request = 0)
{
    viewer::log::write("error", event,
                       {{"request", std::to_string(request)},
                        {"code", std::to_string(static_cast<int>(error.code))},
                        {"hr", viewer::log::hresult(error.hresult)},
                        {"diagnostic", error.diagnostic}});
}

void log_engine_error(std::string_view event, const gs::engine::EngineError &error,
                      gs::engine::RequestId request)
{
    if (const auto *render = std::get_if<gs::render::RenderError>(&error))
        log_render_error(event, *render, request);
    else
    {
        const auto &load = std::get<gs::io::LoadError>(error);
        viewer::log::write("error", event,
                           {{"request", std::to_string(request)},
                            {"code", std::to_string(static_cast<int>(load.code))},
                            {"stage", std::to_string(static_cast<int>(load.stage))},
                            {"byte_offset", load.byteOffset ? std::to_string(*load.byteOffset)
                                                            : "unknown"},
                            {"diagnostic", load.diagnostic}});
    }
}

void log_current_exception(std::string_view event)
{
    try { throw; }
    catch (const winrt::hresult_error &error)
    {
        viewer::log::write("error", event,
                           {{"hr", viewer::log::hresult(error.code())}});
    }
    catch (const std::exception &error)
    {
        viewer::log::write("error", event, {{"diagnostic", error.what()}});
    }
    catch (...) { viewer::log::write("error", event); }
}
} // namespace

void wait_for_viewer_shutdown()
{
    if (shutdown_thread.joinable()) shutdown_thread.join();
}

MainWindow::MainWindow()
{
    InitializeComponent();
    Title(L"3DGS Viewer");
    Activated([this](auto&&, auto&&) {
        if (!initialized_)
        {
            initialized_ = true;
            initialize_viewer();
        }
    });
}

void MainWindow::initialize_viewer()
{
    viewer::log::write("info", "window_initialize");
    build_interface();
    open_button_.IsEnabled(false);
    connect_events();
    winrt::com_ptr<IWindowNative> native;
    winrt::check_hresult(QueryInterface(IID_PPV_ARGS(native.put())));
    winrt::check_hresult(native->get_WindowHandle(&hwnd_));
    SetWindowSubclass(hwnd_, keyboard_proc, 1, reinterpret_cast<DWORD_PTR>(this));
    auto created = gs::engine::create_engine();
    if (auto *ready = std::get_if<std::unique_ptr<gs::engine::IEngine>>(&created))
    {
        engine_ = std::move(*ready);
        open_button_.IsEnabled(true);
        const auto startup = engine_->snapshot();
        const char *sort_mode = startup.stats.sort_shader_mode ==
            gs::render::SortShaderMode::FixedWave32 ? "fixed_wave32" :
            startup.stats.sort_shader_mode == gs::render::SortShaderMode::WaveAgnostic ?
            "wave_agnostic" : "standard";
        viewer::log::write("info", "engine_created",
                           {{"generation", std::to_string(startup.surface_generation)},
                            {"sort_mode", sort_mode},
                            {"cuda_available", startup.stats.cuda_available ? "true" : "false"},
                            {"sort_self_test", startup.stats.sort_self_test_passed ? "passed" : "not_run"},
                            {"wave32_fallback_hr", viewer::log::hresult(
                                startup.stats.wave32_fallback_hr)}});
        try { create_surface(); if (generation_) set_status(L"就绪"); }
        catch (...) { log_current_exception("surface_create_exception"); set_status(L"无法创建渲染视口"); }
    }
    else
    {
        log_render_error("engine_create_failed", std::get<gs::render::RenderError>(created));
        set_status(L"当前设备不支持此渲染器");
    }
    int count = 0;
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (args)
    {
        if (count == 2) initial_path_ = args[1];
        LocalFree(args);
    }
    try_open_initial();
}

void MainWindow::build_interface()
{
    root_ = Content().as<Grid>();
    scene_panel_ = root_.FindName(L"ScenePanel").as<SwapChainPanel>();
    open_button_ = root_.FindName(L"OpenButton").as<Button>();
    close_button_ = root_.FindName(L"CloseButton").as<Button>();
    fit_button_ = root_.FindName(L"FitButton").as<Button>();
    reset_button_ = root_.FindName(L"ResetButton").as<Button>();
    flip_y_button_ = root_.FindName(L"FlipYButton").as<Microsoft::UI::Xaml::Controls::Primitives::ToggleButton>();
    cancel_button_ = root_.FindName(L"CancelButton").as<Button>();
    orbit_button_ = root_.FindName(L"OrbitButton").as<RadioButton>();
    fly_button_ = root_.FindName(L"FlyButton").as<RadioButton>();
    empty_text_ = root_.FindName(L"EmptyText").as<TextBlock>();
    busy_text_ = root_.FindName(L"BusyText").as<TextBlock>();
    cuda_indicator_ = root_.FindName(L"CudaIndicator").as<Border>();
    status_text_ = root_.FindName(L"StatusText").as<TextBlock>();
    model_text_ = root_.FindName(L"ModelText").as<TextBlock>();
    busy_panel_ = root_.FindName(L"BusyPanel").as<Border>();
    measure_button_ = root_.FindName(L"MeasureButton")
                          .as<Microsoft::UI::Xaml::Controls::Primitives::ToggleButton>();
    import_metric_button_ = root_.FindName(L"ImportMetricButton").as<Button>();
    restart_measurement_button_ = root_.FindName(L"RestartMeasurementButton").as<Button>();
    exit_measurement_button_ = root_.FindName(L"ExitMeasurementButton").as<Button>();
    measurement_panel_ = root_.FindName(L"MeasurementPanel").as<Border>();
    measurement_hint_ = root_.FindName(L"MeasurementHint").as<TextBlock>();
    metric_quality_text_ = root_.FindName(L"MetricQualityText").as<TextBlock>();
    measurement_result_ = root_.FindName(L"MeasurementResult").as<TextBlock>();
    measurement_overlay_ = root_.FindName(L"MeasurementOverlay").as<Canvas>();
    auto brush = Microsoft::UI::Xaml::Media::SolidColorBrush{Windows::UI::Color{255, 255, 202, 75}};
    measurement_line_ = Microsoft::UI::Xaml::Shapes::Line{};
    measurement_line_.Stroke(brush);
    measurement_line_.StrokeThickness(2);
    marker_a_ = TextBlock{};
    marker_b_ = TextBlock{};
    marker_a_.Text(L"● A");
    marker_b_.Text(L"● B");
    for (auto marker : {marker_a_, marker_b_})
    {
        marker.Foreground(brush);
        marker.FontSize(18);
        marker.Visibility(Visibility::Collapsed);
    }
    measurement_overlay_.Children().Append(measurement_line_);
    measurement_overlay_.Children().Append(marker_a_);
    measurement_overlay_.Children().Append(marker_b_);
}

void MainWindow::connect_events()
{
    root_.FindName(L"PublishersButton").as<Button>().Click([this](auto&&, auto&&) { manage_publishers(); });
    root_.FindName(L"AuthorizationButton").as<Button>().Click([this](auto&&, auto&&) { enroll_device(); });
    open_button_.Click([this](auto&&, auto&&) { pick_file(); });
    measure_button_.Checked([this](auto &&, auto &&) {
        if (!updating_measure_button_)
            set_measurement_mode(true);
    });
    measure_button_.Unchecked([this](auto &&, auto &&) {
        if (!updating_measure_button_)
            set_measurement_mode(false);
    });
    import_metric_button_.Click([this](auto &&, auto &&) { pick_metric(); });
    restart_measurement_button_.Click([this](auto &&, auto &&) {
        if (engine_)
            engine_->clear_measurement();
    });
    exit_measurement_button_.Click([this](auto &&, auto &&) { set_measurement_mode(false); });
    close_button_.Click([this](auto&&, auto&&) { if (engine_) engine_->close(); });
    cancel_button_.Click([this](auto&&, auto&&) {
        if (engine_) engine_->cancel(request_id_);
        finish_busy();
        set_status(engine_ && engine_->snapshot().active_scene ? L"已取消，继续显示当前模型" : L"已取消");
    });
    fit_button_.Click([this](auto&&, auto&&) { camera_command(gs::engine::CameraAction::Fit); });
    reset_button_.Click([this](auto&&, auto&&) { camera_command(gs::engine::CameraAction::Reset); });
    flip_y_button_.Checked([this](auto&&, auto&&) {
        if (!updating_flip_button_) set_flip_y(true);
    });
    flip_y_button_.Unchecked([this](auto&&, auto&&) {
        if (!updating_flip_button_) set_flip_y(false);
    });
    orbit_button_.Checked([this](auto&&, auto&&) {
        fly_mode_ = false;
        camera_command(gs::engine::CameraAction::OrbitMode);
        fly_capture_ = false; keys_.fill(false); scene_panel_.ReleasePointerCaptures();
    });
    fly_button_.Checked([this](auto&&, auto&&) {
        fly_mode_ = true;
        camera_command(gs::engine::CameraAction::FlyMode); keys_.fill(false);
    });
    scene_panel_.SizeChanged([this](auto&&, auto&&) {
        if (flip_y_)
            scene_panel_.RenderTransform().as<Microsoft::UI::Xaml::Media::ScaleTransform>().CenterX(scene_panel_.ActualWidth() / 2);
        if (!generation_ && engine_) create_surface();
        else resize_surface();
        try_open_initial();
    });
    xaml_root_ = scene_panel_.XamlRoot();
    if (xaml_root_)
        xaml_root_changed_ = xaml_root_.Changed([this](auto&&, auto&&) { resize_surface(); });
    scene_panel_.PointerPressed([this](auto&&, auto&& args) {
        last_pointer_ = args.GetCurrentPoint(root_).Position();
        pointer_down_ = last_pointer_;
        measurement_click_ =
            measurement_mode_ && args.GetCurrentPoint(root_).Properties().IsLeftButtonPressed();
        measurement_drag_ = false;
        right_drag_ = args.GetCurrentPoint(root_).Properties().IsRightButtonPressed();
        dragging_ = true;
        if (fly_mode_) fly_capture_ = true;
        scene_panel_.CapturePointer(args.Pointer());
    });
    scene_panel_.PointerMoved([this](auto&&, auto&& args) { on_pointer_move(args); });
    scene_panel_.PointerReleased([this](auto &&, auto &&args) {
        const auto point = args.GetCurrentPoint(root_).Position();
        if (measurement_click_ && !measurement_drag_ && measurement_mode_ && engine_ &&
            std::hypot(point.X - pointer_down_.X, point.Y - pointer_down_.Y) <= 4)
        {
            auto origin = measurement_overlay_.TransformToVisual(root_).TransformPoint({0, 0});
            const double scale = scene_panel_.XamlRoot().RasterizationScale();
            double x = std::floor((point.X - origin.X) * scale),
                   y = std::floor((point.Y - origin.Y) * scale);
            auto size = viewport();
            if (x >= 0 && y >= 0 && x < size.physical_width && y < size.physical_height)
            {
                if (flip_y_)
                    x = size.physical_width - 1 - x;
                auto measurement = engine_->snapshot().measurement;
                if (!measurement.b && !measurement.picking && !measurement.importing)
                    if (auto error = engine_->measure_at(x, y))
                        measurement_hint_.Text(measurement_error(*error));
            }
        }
        measurement_click_ = false;
        dragging_ = false;
        if (!fly_capture_)
            scene_panel_.ReleasePointerCaptures();
    });
    scene_panel_.PointerCanceled([this](auto &&, auto &&) {
        measurement_click_ = false;
        dragging_ = fly_capture_ = false;
        keys_.fill(false);
        scene_panel_.ReleasePointerCaptures();
    });
    scene_panel_.PointerWheelChanged([this](auto&&, auto&& args) {
        if (!engine_ || !scene_ready_ || fly_mode_) return;
        camera_command(gs::engine::CameraAction::Dolly,
                       args.GetCurrentPoint(scene_panel_).Properties().MouseWheelDelta() / 120.0);
    });
    scene_panel_.DragOver([](auto&&, auto&& args) {
        args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Copy);
    });
    scene_panel_.Drop([this](auto&&, auto&& args) { accept_drop(args); });
    timer_ = DispatcherTimer{};
    timer_.Interval(std::chrono::milliseconds(16));
    timer_.Tick([this](auto&&, auto&&) {
        update_engine();
        auto now = std::chrono::steady_clock::now();
        auto dt = std::chrono::duration<double>(now - last_tick_).count();
        last_tick_ = now;
        if (waiting_for_detach_ && now - detach_started_ > std::chrono::seconds(5))
        {
            waiting_for_detach_ = false;
            release_surface();
            Close();
            return;
        }
        if (engine_ && scene_ready_ && fly_capture_ &&
            std::any_of(keys_.begin(), keys_.end(), [](bool v) { return v; }))
        {
            camera_command(gs::engine::CameraAction::Fly,
                           double(keys_[3]) - double(keys_[2]),
                           double(keys_[5]) - double(keys_[4]),
                           double(keys_[0]) - double(keys_[1]), dt, shift_);
        }
    });
    timer_.Start();
    app_window_ = AppWindow();
    app_window_closing_ = app_window_.Closing([this](auto&&, Microsoft::UI::Windowing::AppWindowClosingEventArgs const& args) {
        if (!generation_ || !engine_) return;
        args.Cancel(true);
        if (waiting_for_detach_) return;
        waiting_for_detach_ = true;
        detach_started_ = std::chrono::steady_clock::now();
        engine_->detach_swapchain(generation_);
    });
    Closed([this](auto&&, auto&&) {
        viewer::log::write("info", "window_closed");
        closing_ = true;
        timer_.Stop();
        if (xaml_root_) xaml_root_.Changed(xaml_root_changed_);
        if (app_window_) app_window_.Closing(app_window_closing_);
        RemoveWindowSubclass(hwnd_, keyboard_proc, 1);
        release_surface();
        if (engine_)
        {
            engine_->request_shutdown();
            shutdown_thread = std::jthread([engine = std::move(engine_)]() mutable { engine.reset(); });
        }
    });
}

gs::render::Viewport MainWindow::viewport() const
{
    if (!scene_panel_ || !scene_panel_.XamlRoot()) return {};
    const double scale = scene_panel_.XamlRoot().RasterizationScale();
    const double width = scene_panel_.ActualWidth() * scale;
    const double height = scene_panel_.ActualHeight() * scale;
    if (width < 1 || height < 1) return {};
    return {static_cast<uint32_t>(std::min(16384.0, std::round(width))),
            static_cast<uint32_t>(std::min(16384.0, std::round(height)))};
}

void MainWindow::create_surface()
{
    auto size = viewport();
    if (!engine_ || !size.physical_width || !size.physical_height) return;
    const auto generation = engine_->snapshot().surface_generation;
    if (!generation) return;
    winrt::com_ptr<ID3D12CommandQueue> queue;
    queue.attach(engine_->addref_surface_queue(generation));
    if (!queue)
    {
        viewer::log::write("error", "surface_queue_unavailable",
                           {{"generation", std::to_string(generation)}});
        set_status(L"无法初始化图形设备");
        return;
    }
    winrt::com_ptr<IDXGIFactory2> factory;
    winrt::check_hresult(CreateDXGIFactory2(0, IID_PPV_ARGS(factory.put())));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = size.physical_width;
    desc.Height = size.physical_height;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 3;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    winrt::com_ptr<IDXGISwapChain1> base;
    winrt::check_hresult(factory->CreateSwapChainForComposition(queue.get(), &desc, nullptr, base.put()));
    swapchain_ = base.as<IDXGISwapChain3>();
    const float inverse_scale = 1.0f / static_cast<float>(scene_panel_.XamlRoot().RasterizationScale());
    DXGI_MATRIX_3X2_F matrix{inverse_scale, 0, 0, inverse_scale, 0, 0};
    winrt::check_hresult(swapchain_->SetMatrixTransform(&matrix));
    auto native = scene_panel_.as<ISwapChainPanelNative>();
    winrt::check_hresult(native->SetSwapChain(swapchain_.get()));
    if (auto error = engine_->attach_swapchain(generation, swapchain_.get()))
    {
        log_render_error("surface_attach_failed", *error);
        release_surface();
        set_status(L"无法绑定渲染视口");
        return;
    }
    generation_ = generation;
    viewer::log::write("info", "surface_attached",
                       {{"generation", std::to_string(generation)},
                        {"width", std::to_string(size.physical_width)},
                        {"height", std::to_string(size.physical_height)}});
    resize_surface();
}

void MainWindow::release_surface()
{
    if (generation_)
        viewer::log::write("info", "surface_released",
                           {{"generation", std::to_string(generation_)}});
    if (scene_panel_)
        if (auto native = scene_panel_.try_as<ISwapChainPanelNative>()) native->SetSwapChain(nullptr);
    swapchain_ = nullptr;
    generation_ = 0;
}

void MainWindow::resize_surface()
{
    if (swapchain_ && scene_panel_.XamlRoot())
    {
        const float inverse_scale = 1.0f / static_cast<float>(scene_panel_.XamlRoot().RasterizationScale());
        DXGI_MATRIX_3X2_F matrix{inverse_scale, 0, 0, inverse_scale, 0, 0};
        winrt::check_hresult(swapchain_->SetMatrixTransform(&matrix));
    }
    if (engine_ && generation_)
        if (auto error = engine_->resize(generation_, viewport()))
            log_render_error("surface_resize_failed", *error);
}
void MainWindow::set_busy(std::wstring_view text)
{
    if (busy_panel_.Visibility() != Visibility::Visible ||
        std::wstring_view{busy_text_.Text()} != text)
        busy_text_.Text(hstring{text});
    if (busy_panel_.Visibility() != Visibility::Visible)
        busy_panel_.Visibility(Visibility::Visible);
}
void MainWindow::finish_busy() { busy_panel_.Visibility(Visibility::Collapsed); }
void MainWindow::set_status(std::wstring_view text) { status_text_.Text(hstring{text}); }
void MainWindow::camera_command(gs::engine::CameraAction action, double x, double y,
                                double z, double seconds, bool fast)
{
    if (engine_ && engine_->camera_command({action, x, y, z, seconds, fast}) &&
        (action == gs::engine::CameraAction::Fit || action == gs::engine::CameraAction::Reset))
        set_status(L"无法调整视角");
}
void MainWindow::set_flip_y(bool enabled)
{
    gs::engine::CameraCommand command{gs::engine::CameraAction::FlipY};
    command.flip_enabled = enabled;
    if (!engine_ || engine_->camera_command(command))
    {
        updating_flip_button_ = true;
        flip_y_button_.IsChecked(flip_y_);
        updating_flip_button_ = false;
        set_status(L"无法翻转视角");
        return;
    }
    flip_y_ = enabled;
    if (enabled)
    {
        auto transform = Microsoft::UI::Xaml::Media::ScaleTransform{};
        transform.ScaleX(-1);
        transform.CenterX(scene_panel_.ActualWidth() / 2);
        scene_panel_.RenderTransform(transform);
    }
    else scene_panel_.RenderTransform(Microsoft::UI::Xaml::Media::Transform{nullptr});
}
winrt::fire_and_forget MainWindow::install_license(std::filesystem::path path)
{
    auto lifetime = get_strong();
    try
    {
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        bool ok = gs::io::import_license(path);
        co_await ui;
        if (!closing_) set_status(ok ? L"授权已导入，请打开加密模型" : L"许可无效，请核对发布公钥和授权设备");
    }
    catch (...) { log_current_exception("license_import_failed"); }
}
winrt::fire_and_forget MainWindow::manage_publishers(std::filesystem::path path)
{
    auto lifetime = get_strong();
    try
    {
        winrt::apartment_context ui;
        std::wstring message;
        while (!closing_)
        {
            std::wstring id;
            if (path.empty())
            {
                co_await winrt::resume_background();
                auto items = gs::io::list_publishers();
                co_await ui;
                if (closing_) co_return;
                ContentDialog dialog;
                dialog.XamlRoot(root_.XamlRoot());
                dialog.Title(box_value(L"发布者公钥"));
                StackPanel panel;
                panel.Spacing(10);
                TextBlock hint;
                hint.Text(message.empty() ? (items.empty() ? L"尚未添加公钥。请从可信发布者获取 .gspub 文件。" : L"选择用户导入的公钥可移除信任。随程序部署的公钥为只读。") : message.c_str());
                hint.TextWrapping(TextWrapping::Wrap);
                panel.Children().Append(hint);
                ListView list;
                list.MaxHeight(300);
                for (auto &item : items)
                {
                    TextBlock row;
                    row.Text((item.deployed ? L"程序部署 · 只读" : L"用户导入") + std::wstring(L"  /  SHA-256\n") + item.fingerprint.substr(0,32) + L"\n" + item.fingerprint.substr(32));
                    row.IsTextSelectionEnabled(true);
                    list.Items().Append(row);
                }
                panel.Children().Append(list);
                dialog.Content(panel);
                dialog.PrimaryButtonText(L"导入公钥");
                dialog.SecondaryButtonText(L"移除所选");
                dialog.IsSecondaryButtonEnabled(false);
                auto token = list.SelectionChanged([&](auto&&,auto&&) {
                    auto i = list.SelectedIndex();
                    dialog.IsSecondaryButtonEnabled(i >= 0 && !items.at(i).deployed);
                });
                dialog.CloseButtonText(L"完成");
                auto result = co_await dialog.ShowAsync();
                list.SelectionChanged(token);
                if (closing_ || result == ContentDialogResult::None) co_return;
                if (result == ContentDialogResult::Secondary) id = items.at(list.SelectedIndex()).fingerprint;
                else
                {
                    Windows::Storage::Pickers::FileOpenPicker picker;
                    picker.FileTypeFilter().Append(L".gspub");
                    winrt::check_hresult(picker.as<IInitializeWithWindow>()->Initialize(hwnd_));
                    auto file = co_await picker.PickSingleFileAsync();
                    if (closing_ || !file) co_return;
                    path = file.Path().c_str();
                }
            }
            bool adding = !path.empty();
            if (adding)
            {
                co_await winrt::resume_background();
                id = gs::io::publisher_fingerprint(path);
                co_await ui;
                if (closing_) co_return;
                if (id.empty()) { message = L"公钥无效，请选择完整的 .gspub 文件。"; path.clear(); continue; }
            }
            ContentDialog confirm;
            confirm.XamlRoot(root_.XamlRoot());
            confirm.Title(box_value(adding ? L"信任此发布者？" : L"移除此公钥？"));
            std::wstring note = adding ? L"请向发布者核对 SHA-256 指纹" : L"保留已有许可证，后续打开需重新信任此公钥。";
            confirm.Content(box_value(note + L"\n" + id.substr(0,32) + L"\n" + id.substr(32)));
            confirm.PrimaryButtonText(adding ? L"信任并导入" : L"移除");
            confirm.CloseButtonText(L"取消");
            auto choice = co_await confirm.ShowAsync();
            if (closing_) co_return;
            if (choice == ContentDialogResult::Primary)
            {
                co_await winrt::resume_background();
                bool ok = adding ? gs::io::import_publisher(path,id) : gs::io::remove_publisher(id);
                co_await ui;
                message = adding ? (ok ? L"已导入发布公钥" : L"公钥已存在、冲突或文件不可用") : (ok ? L"已移除发布公钥" : L"无法移除此公钥");
            }
            path.clear();
        }
    }
    catch (...) { if (!closing_) set_status(L"无法管理发布公钥，请检查文件及目录权限"); }
}
winrt::fire_and_forget MainWindow::enroll_device()
{
    auto lifetime = get_strong();
    try
    {
        ContentDialog dialog;
        dialog.XamlRoot(root_.XamlRoot());
        dialog.Title(box_value(L"模型授权"));
        dialog.Content(box_value(L"已有 .gslic 许可证？可直接拖入窗口或用“打开模型”导入。申请新授权时优先使用 TPM，软件密钥仅用于兼容设备，保护较弱。"));
        dialog.PrimaryButtonText(L"TPM 请求");
        dialog.SecondaryButtonText(L"软件请求");
        dialog.CloseButtonText(L"取消");
        auto result = co_await dialog.ShowAsync();
        if (closing_ || result == ContentDialogResult::None) co_return;
        Windows::Storage::Pickers::FolderPicker picker;
        picker.FileTypeFilter().Append(L"*");
        winrt::check_hresult(picker.as<IInitializeWithWindow>()->Initialize(hwnd_));
        auto folder = co_await picker.PickSingleFolderAsync();
        if (!folder || closing_) co_return;
        auto path = std::filesystem::path(folder.Path().c_str()) / (L"Device-" + std::to_wstring(GetTickCount64()) + L".gsreq");
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        bool ok = gs::io::export_device_request(path, result == ContentDialogResult::Secondary);
        co_await ui;
        if (!closing_) set_status(ok ? L"已导出 .gsreq，请将请求交给发布者" : L"无法创建设备请求，请检查密钥提供程序及目标目录");
    }
    catch (...) { log_current_exception("device_request_failed"); }
}
void MainWindow::open_path(std::filesystem::path path)
{
    if (!_wcsicmp(path.extension().c_str(), L".gspub")) { manage_publishers(std::move(path)); return; }
    if (!_wcsicmp(path.extension().c_str(), L".gslic")) { install_license(std::move(path)); return; }
    if (!engine_) return;
    viewer::log::write("info", "model_open_requested",
                       {{"extension", viewer::log::utf8(path.extension().wstring())}});
    auto request = engine_->open({path});
    if (auto *id = std::get_if<gs::engine::RequestId>(&request))
    {
        request_id_ = *id;
        request_started_ = std::chrono::steady_clock::now();
        viewer::log::write("info", "model_open_queued",
                           {{"request", std::to_string(request_id_)}});
    }
    else
    {
        log_render_error("model_open_rejected", std::get<gs::render::RenderError>(request));
        set_status(L"无法打开此模型文件");
        return;
    }
    pending_path_ = std::move(path);
    set_busy(L"正在读取模型");
    set_status(L"正在打开模型");
}

void MainWindow::try_open_initial()
{
    if (initial_path_.empty() || !engine_ ||
        !viewport().physical_width) return;
    auto path = std::move(initial_path_);
    initial_path_.clear();
    open_path(std::move(path));
}

winrt::fire_and_forget MainWindow::pick_file()
{
    auto lifetime = get_strong();
    keys_.fill(false); dragging_ = fly_capture_ = false;
    scene_panel_.ReleasePointerCaptures();
    try
    {
        Windows::Storage::Pickers::FileOpenPicker picker;
        picker.FileTypeFilter().Append(L".ply");
        picker.FileTypeFilter().Append(L".spz");
        picker.FileTypeFilter().Append(L".eply");
        picker.FileTypeFilter().Append(L".espz");
        picker.FileTypeFilter().Append(L".gspub");
        picker.FileTypeFilter().Append(L".gslic");
        auto initialize = picker.as<IInitializeWithWindow>();
        winrt::check_hresult(initialize->Initialize(hwnd_));
        auto file = co_await picker.PickSingleFileAsync();
        if (!closing_ && file) open_path(std::filesystem::path{file.Path().c_str()});
    }
    catch (...) { log_current_exception("file_picker_failed"); if (!closing_) set_status(L"无法打开文件选择器"); }
}
winrt::fire_and_forget MainWindow::accept_drop(DragEventArgs args)
{
    auto lifetime = get_strong();
    auto deferral = args.GetDeferral();
    try
    {
        if (!args.DataView().Contains(Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems()))
            set_status(L"请选择本地模型文件");
        else
        {
            auto items = co_await args.DataView().GetStorageItemsAsync();
            if (!closing_)
            {
                if (items.Size() != 1 || !items.GetAt(0).IsOfType(Windows::Storage::StorageItemTypes::File))
                    set_status(L"一次只能打开一个模型文件");
                else
                    open_path(std::filesystem::path{items.GetAt(0).Path().c_str()});
            }
        }
    }
    catch (...) { log_current_exception("model_drop_failed"); if (!closing_) set_status(L"无法读取拖入的文件"); }
    deferral.Complete();
}

void MainWindow::on_pointer_move(Microsoft::UI::Xaml::Input::PointerRoutedEventArgs args)
{
    if (!engine_ || !scene_ready_ || (!dragging_ && !fly_capture_)) return;
    auto point = args.GetCurrentPoint(root_).Position();
    if (measurement_click_ && !measurement_drag_)
    {
        if (std::hypot(point.X - pointer_down_.X, point.Y - pointer_down_.Y) <= 4)
            return;
        measurement_drag_ = true;
    }
    const double dx = point.X - last_pointer_.X;
    const double dy = point.Y - last_pointer_.Y;
    last_pointer_ = point;
    if (fly_mode_)
        camera_command(gs::engine::CameraAction::Look, dx, dy);
    else if (right_drag_)
        camera_command(gs::engine::CameraAction::Pan, dx, dy);
    else
        camera_command(gs::engine::CameraAction::Orbit, -dx, -dy);
}

void MainWindow::on_key(UINT message, WPARAM key)
{
    if (message == WM_KILLFOCUS || (message == WM_ACTIVATE && LOWORD(key) == WA_INACTIVE))
    {
        measurement_click_ = dragging_ = false;
        keys_.fill(false); shift_ = false; fly_capture_ = false;
        scene_panel_.ReleasePointerCaptures();
        return;
    }
    if (message != WM_KEYDOWN && message != WM_KEYUP) return;
    const bool down = message == WM_KEYDOWN;
    if (key == VK_ESCAPE && down)
    {
        if (measurement_mode_ && !metric_picker_open_)
            set_measurement_mode(false);
        fly_capture_ = false; dragging_ = false; keys_.fill(false);
        scene_panel_.ReleasePointerCaptures();
    }
    if (key == VK_SHIFT) shift_ = down;
    const wchar_t* names = L"WSADQE";
    for (size_t i = 0; i < 6; ++i) if (key == names[i]) keys_[i] = down;
}

LRESULT CALLBACK MainWindow::keyboard_proc(HWND hwnd, UINT message, WPARAM key, LPARAM other,
                                           UINT_PTR, DWORD_PTR data)
{
    auto *self = reinterpret_cast<MainWindow *>(data);
    if (self && !self->closing_) self->on_key(message, key);
    return DefSubclassProc(hwnd, message, key, other);
}

void MainWindow::update_engine()
{
    if (!engine_ || closing_) return;
    for (const auto &event : engine_->poll_events())
    {
        using Kind = gs::engine::EngineEvent::Kind;
        switch (event.kind)
        {
        case Kind::DeviceLost:
            if (event.error) log_engine_error("device_lost", *event.error, event.request);
            else viewer::log::write("warn", "device_lost");
            keys_.fill(false); fly_capture_ = dragging_ = false;
            flip_y_button_.IsEnabled(false);
            release_surface();
            if (waiting_for_detach_) { waiting_for_detach_ = false; Close(); return; }
            set_busy(L"正在恢复图形设备");
            engine_->acknowledge_device_release(event.generation);
            break;
        case Kind::SurfaceDetached:
            viewer::log::write("info", "surface_detached",
                               {{"generation", std::to_string(event.generation)}});
            if (waiting_for_detach_ && event.generation == generation_)
            {
                release_surface(); waiting_for_detach_ = false; Close(); return;
            }
            break;
        case Kind::SurfaceRebindRequired:
            viewer::log::write("info", "surface_rebind_requested",
                               {{"generation", std::to_string(event.generation)}});
            release_surface();
            try { create_surface(); }
            catch (...) { log_current_exception("surface_rebind_failed"); set_status(L"无法恢复渲染视口"); }
            break;
        case Kind::SceneReady:
            if (event.request == request_id_)
            {
                const auto snapshot = engine_->snapshot();
                const auto scene = snapshot.active_scene;
                const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - request_started_).count();
                viewer::log::write("info", "scene_ready",
                                   {{"request", std::to_string(event.request)},
                                    {"splats", scene ? std::to_string(scene->count) : "unknown"},
                                    {"sh_degree", scene ? std::to_string(scene->sh_degree) : "unknown"},
                                    {"input_bytes", snapshot.load_progress &&
                                                            snapshot.load_progress->totalBytes
                                                        ? std::to_string(
                                                              *snapshot.load_progress->totalBytes)
                                                        : "unknown"},
                                    {"open_elapsed_ms", std::to_string(elapsed_ms)}});
                active_model_name_ = pending_path_.filename().wstring();
                model_text_.Text(hstring{active_model_name_});
                empty_text_.Visibility(Visibility::Collapsed);
                close_button_.IsEnabled(true); fit_button_.IsEnabled(true);
                reset_button_.IsEnabled(true); flip_y_button_.IsEnabled(true);
                camera_command(fly_mode_ ? gs::engine::CameraAction::FlyMode
                                         : gs::engine::CameraAction::OrbitMode);
                finish_busy(); set_status(L"就绪");
            }
            else
                viewer::log::write("info", "scene_ready_superseded",
                                   {{"request", std::to_string(event.request)}});
            break;
        case Kind::SceneFailed:
            if (event.request == request_id_)
                viewer::log::write("info", "model_open_duration",
                                   {{"request", std::to_string(event.request)},
                                    {"open_elapsed_ms", std::to_string(
                                        std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - request_started_)
                                            .count())}});
            if (event.error) log_engine_error("scene_failed", *event.error, event.request);
            else viewer::log::write("error", "scene_failed",
                                    {{"request", std::to_string(event.request)}});
            if (event.request == request_id_ &&
                (!event.error || !std::holds_alternative<gs::render::RenderError>(*event.error) ||
                 std::get<gs::render::RenderError>(*event.error).code !=
                     gs::render::RenderErrorCode::Cancelled))
            {
                finish_busy();
                const bool out_of_memory = event.error &&
                    ((std::holds_alternative<gs::io::LoadError>(*event.error) &&
                      std::get<gs::io::LoadError>(*event.error).code == gs::io::LoadErrorCode::OutOfMemory) ||
                     (std::holds_alternative<gs::render::RenderError>(*event.error) &&
                      std::get<gs::render::RenderError>(*event.error).code ==
                          gs::render::RenderErrorCode::OutOfVideoMemory));
                if (event.error && std::holds_alternative<gs::io::LoadError>(*event.error) &&
                    std::get<gs::io::LoadError>(*event.error).diagnostic == "Model authorization required")
                    set_status(L"未找到有效授权，请确认发布公钥并手动拖入本机 .gslic 许可证");
                else set_status(out_of_memory ? L"内存或显存不足，当前模型仍可浏览" : L"无法打开此模型文件");
            }
            break;
        case Kind::SceneCleared:
            viewer::log::write("info", "scene_cleared");
            active_model_name_.clear();
            model_text_.Text(L""); empty_text_.Visibility(Visibility::Visible);
            close_button_.IsEnabled(false); fit_button_.IsEnabled(false);
            reset_button_.IsEnabled(false); flip_y_button_.IsEnabled(false);
            finish_busy(); set_status(L"就绪");
            break;
        case Kind::DeviceRestored:
            viewer::log::write("info", "device_restored",
                               {{"generation", std::to_string(event.generation)}});
            mitigation_notice_request_ = 0;
            flip_y_button_.IsEnabled(engine_->snapshot().active_scene.has_value());
            finish_busy(); set_status(L"就绪"); break;
        case Kind::Fault:
            if (event.error) log_engine_error("engine_fault", *event.error, event.request);
            else viewer::log::write("error", "engine_fault");
            finish_busy(); set_status(L"图形设备恢复失败"); break;
        default: break;
        }
    }
    const auto state = engine_->snapshot();
    update_measurement(state);
    cuda_indicator_.Visibility(state.active_scene && state.stats.cuda_sort_active ?
                               Visibility::Visible : Visibility::Collapsed);
    const auto now = std::chrono::steady_clock::now();
    if (state.active_scene && state.stats.memory_mitigation &&
        state.active_request != mitigation_notice_request_)
    {
        mitigation_notice_request_ = state.active_request;
        const auto degree = std::to_wstring(state.stats.active_sh_degree);
        const auto stride = state.stats.active_point_stride;
        const std::wstring suffix = stride > 1 ? L", 1/" + std::to_wstring(stride) +
                                                  L" 点" : L"";
        model_text_.Text(hstring{active_model_name_ + L" (SH" + degree + suffix + L")"});
        set_status(stride > 1 ? L"显存紧张，已抽样显示模型；原始文件未修改" :
                                L"显存紧张，已自动降低球谐阶数；模型可继续浏览");
        viewer::log::write("warn", "memory_mitigation",
                           {{"request", std::to_string(state.active_request)},
                            {"source_sh_degree", std::to_string(state.active_scene->sh_degree)},
                            {"render_sh_degree", std::to_string(state.stats.active_sh_degree)},
                            {"rendered_splats", std::to_string(state.stats.active_splats)},
                            {"point_stride", std::to_string(stride)}});
    }
    if (state.active_scene && state.stats.presented_frame_id != 0 &&
        state.stats.presented_frame_id != last_logged_frame_ &&
        now - last_metrics_ >= std::chrono::seconds(5))
    {
        const auto &stats = state.stats;
        viewer::log::write("info", "render_sample",
                           {{"request", std::to_string(state.active_request)},
                            {"frame", std::to_string(stats.presented_frame_id)},
                            {"cpu_frame_ms", std::to_string(stats.cpu_frame_ms.value_or(-1))},
                            {"gpu_frame_ms", std::to_string(stats.gpu_frame_ms.value_or(-1))},
                            {"gpu_sort_ms", std::to_string(stats.gpu_sort_ms.value_or(-1))},
                            {"cuda_sort_active", stats.cuda_sort_active ? "true" : "false"},
                            {"render_sh_degree", std::to_string(stats.active_sh_degree)},
                            {"rendered_splats", std::to_string(stats.active_splats)},
                            {"drawn_splats", std::to_string(stats.drawn_splats)},
                            {"local_budget_bytes", std::to_string(stats.local_budget_bytes)},
                            {"local_usage_bytes", std::to_string(stats.local_usage_bytes)}});
        last_logged_frame_ = stats.presented_frame_id;
        last_metrics_ = now;
    }
    scene_ready_ = state.active_scene.has_value() &&
                   state.phase != gs::engine::Phase::Recovering &&
                   state.phase != gs::engine::Phase::Closing &&
                   state.phase != gs::engine::Phase::Failed;
    if (state.phase == gs::engine::Phase::Uploading)
        set_busy(L"正在准备画面");
    else if (state.phase == gs::engine::Phase::Loading && state.load_progress)
    {
        switch (state.load_progress->stage)
        {
        case gs::io::LoadStage::Opening: set_busy(L"正在打开文件"); break;
        case gs::io::LoadStage::Inspecting: set_busy(L"正在检查模型"); break;
        case gs::io::LoadStage::Decoding: set_busy(L"正在读取模型"); break;
        case gs::io::LoadStage::Validating: set_busy(L"正在验证模型"); break;
        default: break;
        }
    }
}
}

#include "MainWindow.g.cpp"
