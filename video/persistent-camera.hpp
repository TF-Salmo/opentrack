#pragma once

#include "camera.hpp"
#include "compat/timer.hpp"

#include <memory>
#include <tuple>

#include <QMutex>
#include <QString>

namespace video {

// A camera that's opened again by itself when it stops sending frames,
// for instance because of a USB dropout.
//
// open(), close() and get_frame() must not be called at the same time.
// show_dialog() can be called from the GUI thread at any time.
//
// When waiting in the GUI thread for a thread that uses this class, do so with
// wait_for_thread(). Some cameras need the GUI thread for starting and stopping.
class OTR_VIDEO_EXPORT persistent_camera final
{
public:
    using info = impl::camera::info;

    persistent_camera();
    ~persistent_camera();

    persistent_camera(const persistent_camera&) = delete;
    persistent_camera& operator=(const persistent_camera&) = delete;

    // Like make_camera(), uses some other camera if there's none with that name.
    [[nodiscard]] bool open(const QString& name, const info& args);
    void close();

    // False after close() or if open() failed. Stays true during a dropout.
    bool is_open() const { return !name_.isEmpty(); }

    // If there's no new frame, sleeps or tries to open the camera again.
    // The frame's data remains valid until the next call.
    std::tuple<frame, bool> get_frame();

    // Does nothing if the camera isn't responding.
    bool show_dialog();

    // as filled in by the camera
    const info& get_info() const { return info_; }

private:
    void set_camera(std::unique_ptr<camera_impl> camera);
    void reopen();

    // Guards the pointer and the camera's use, but not its starting and stopping.
    // These may need the GUI thread, which may be waiting for the mutex.
    QMutex mtx;
    std::unique_ptr<camera_impl> camera_; // null during a dropout

    QString name_; // of the camera that was really opened
    info args_, info_;

    Timer lost_timer;
    bool lost = false;
};

} // ns video
