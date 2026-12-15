#include "persistent-camera.hpp"
#include "compat/sleep.hpp"

#include <utility>

#include <QDebug>
#include <QMutexLocker>

namespace video {

static constexpr double reopen_interval = 2; // seconds
static constexpr int retry_sleep_ms = 50;
static constexpr int dialog_timeout_ms = 500;

persistent_camera::persistent_camera() = default;

persistent_camera::~persistent_camera()
{
    close();
}

void persistent_camera::set_camera(std::unique_ptr<camera_impl> camera)
{
    {
        QMutexLocker l(&mtx);
        std::swap(camera_, camera);
    }
    // the old camera is destroyed here, without holding the mutex
}

bool persistent_camera::open(const QString& name, const info& args)
{
    close();

    QString actual_name;
    auto camera = make_camera(name, &actual_name);
    info started = args;

    if (!camera || !camera->start(started))
        return false;

    name_ = actual_name;
    args_ = args;
    info_ = started;
    lost = false;
    set_camera(std::move(camera));

    return true;
}

void persistent_camera::close()
{
    set_camera(nullptr);
    name_ = {};
}

std::tuple<frame, bool> persistent_camera::get_frame()
{
    {
        QMutexLocker l(&mtx);

        if (camera_)
        {
            const auto result = camera_->get_frame();

            if (std::get<1>(result))
            {
                lost = false;
                return { std::get<0>(result), true };
            }
        }
    }

    if (!lost)
    {
        // it may be a hiccup, don't reopen right away
        lost = true;
        lost_timer.start();
    }
    else if (is_open() && lost_timer.elapsed_seconds() >= reopen_interval)
    {
        reopen();
        lost_timer.start();
        return { frame{}, false };
    }

    // without a camera we get here immediately. don't spin.
    portable::sleep(retry_sleep_ms);
    return { frame{}, false };
}

void persistent_camera::reopen()
{
    // the device has to be closed before it can be opened again
    set_camera(nullptr);

    // null until it's plugged in. never switch to some other camera here.
    auto camera = make_camera_(name_);
    info started = args_;
    started.show_errors = false;

    if (!camera || !camera->start(started))
        return;

    qDebug() << "video: camera reconnected" << name_;

    info_ = started;
    set_camera(std::move(camera));
}

bool persistent_camera::show_dialog()
{
    if (!mtx.tryLock(dialog_timeout_ms))
        return false;

    const bool ret = camera_ && camera_->show_dialog();
    mtx.unlock();
    return ret;
}

} // ns video
