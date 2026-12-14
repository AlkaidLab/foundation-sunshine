#pragma once

#include <deque>
#include <exception>
#include <functional>
#include <optional>
#include <utility>

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>

#include "stream_lifecycle.h"

namespace streaming {
  // Tasks run on the single RTSP executor and may return slow work for
  // the worker. One reservation spans both stages, including the handoff.
  class stream_cleanup_t {
  public:
    using work_t = std::function<void()>;
    using task_t = std::function<work_t()>;

    stream_cleanup_t(boost::asio::io_context &io, stream_lifecycle_t &lifecycle,
                     std::function<void(const char *)> report):
        io_(io), lifecycle_(lifecycle), report_(std::move(report)) {}

    void
    post(task_t task) {
      lifecycle_.queue_cleanup();
      try {
        boost::asio::post(io_, [this, task = std::move(task)]() mutable {
          try {
            queue_.push_back(std::move(task));
          }
          catch (...) {
            lifecycle_.end_cleanup();
            throw;
          }
          drain();
        });
      }
      catch (...) {
        lifecycle_.end_cleanup();
        throw;
      }
    }

    void
    end_prepare() {
      if (lifecycle_.end_prepare()) boost::asio::post(io_, [this] { drain(); });
    }

    // Called after the RTSP executor exits.
    void
    join() {
      if (worker_) worker_->join();
    }

  private:
    template<class F>
    void
    run(F &&stage) {
      try {
        stage();
      }
      catch (const std::exception &e) {
        report_(e.what());
      }
      catch (...) {
        report_("unknown exception");
      }
    }

    void
    drain() {
      while (!busy_ && !queue_.empty() && lifecycle_.can_clean()) {
        auto task = std::move(queue_.front());
        queue_.pop_front();
        run([&] {
          auto work = task();
          if (!work) return;
          if (!worker_) worker_.emplace(1);
          boost::asio::post(*worker_, [this, work = std::move(work)] {
            run(work);
            boost::asio::post(io_, [this] {
              busy_ = false;
              lifecycle_.end_cleanup();
              drain();
            });
          });
          busy_ = true;
        });
        if (!busy_) lifecycle_.end_cleanup();
      }
    }

    boost::asio::io_context &io_;
    stream_lifecycle_t &lifecycle_;
    std::function<void(const char *)> report_;
    std::deque<task_t> queue_;
    std::optional<boost::asio::thread_pool> worker_;
    bool busy_ {};
  };
}  // namespace streaming
