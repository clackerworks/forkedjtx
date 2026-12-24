#include "RigController.hpp"

#include <exception>
#include <QThread>

namespace forkedjtx {

RigController::RigController(EngineConfig const * config, QObject * parent)
  : QObject(parent)
  , config_(config)
  , worker_thread_(new QThread(this))
{
  worker_thread_->setObjectName(QStringLiteral("RigControllerThread"));
  worker_thread_->start();
}

RigController::~RigController()
{
  close();
  worker_thread_->quit();
  worker_thread_->wait(3000);
}

bool RigController::open(bool force)
{
  if (!config_) return false;
  auto const& params = config_->rig_params();
  if (!force && rig_active_ && params == active_params_) {
    return true;
  }

  try {
    close();

    auto rig = factory_.create(params, worker_thread_);
    cached_state_ = TransceiverState {};

    rig_connections_ << connect(this, &RigController::set_transceiver,
                                rig.get(), &Transceiver::set);
    rig_connections_ << connect(rig.get(), &Transceiver::resolution,
                                this, [this](int res) {
                                  rig_resolution_ = res;
                                  Q_EMIT rig_resolution_changed(res);
                                });
    rig_connections_ << connect(rig.get(), &Transceiver::update,
                                this, &RigController::handle_transceiver_update);
    rig_connections_ << connect(rig.get(), &Transceiver::failure,
                                this, &RigController::handle_transceiver_failure);
    rig_connections_ << connect(this, &RigController::start_transceiver,
                                rig.get(), &Transceiver::start);
    rig_connections_ << connect(this, &RigController::stop_transceiver,
                                rig.get(), &Transceiver::stop);

    auto * raw = rig.release();
    connect(worker_thread_, &QThread::finished, raw, &QObject::deleteLater);
    connect(raw, &Transceiver::finished, raw, &QObject::deleteLater, Qt::QueuedConnection);

    active_params_ = params;
    rig_active_ = true;
    Q_EMIT start_transceiver(++command_number_);
    return true;
  } catch (std::exception const& e) {
    handle_transceiver_failure(QString::fromUtf8(e.what()));
    return false;
  }
}

void RigController::close()
{
  if (!rig_active_) return;

  bool was_online = cached_state_.online();
  Q_EMIT stop_transceiver();
  for (auto const& c : rig_connections_) {
    disconnect(c);
  }
  rig_connections_.clear();
  rig_active_ = false;
  cached_state_.online(false);
  if (was_online) {
    Q_EMIT rig_online_changed(false);
  }
}

void RigController::apply_configured_mode()
{
  MODE mode {Transceiver::UNK};
  if (config_) {
    switch (config_->data_mode()) {
    case EngineConfig::data_mode_USB: mode = Transceiver::USB; break;
    case EngineConfig::data_mode_data: mode = Transceiver::DIG_U; break;
    default: break;
    }
  }
  cached_state_.mode(mode);
}

void RigController::set_frequency(Frequency f)
{
  cached_state_.online(true);
  apply_configured_mode();
  cached_state_.frequency(config_ ? config_->apply_calibration(f) : f);
  Q_EMIT set_transceiver(cached_state_, ++command_number_);
}

void RigController::set_tx_frequency(Frequency f)
{
  if (!config_ || !config_->split_mode()) return;
  cached_state_.online(true);
  apply_configured_mode();
  cached_state_.split(f != 0);
  cached_state_.tx_frequency(f ? config_->apply_calibration(f) : 0);
  Q_EMIT set_transceiver(cached_state_, ++command_number_);
}

void RigController::set_mode(MODE m)
{
  cached_state_.online(true);
  cached_state_.mode(m);
  Q_EMIT set_transceiver(cached_state_, ++command_number_);
}

void RigController::set_ptt(bool on)
{
  cached_state_.online(true);
  apply_configured_mode();
  cached_state_.ptt(on);
  Q_EMIT set_transceiver(cached_state_, ++command_number_);
}

void RigController::handle_transceiver_update(TransceiverState const& state,
                                              unsigned sequence_number)
{
  bool was_online = cached_state_.online();
  cached_state_.online(state.online());
  cached_state_.frequency(state.frequency());
  cached_state_.mode(state.mode());
  cached_state_.split(state.split());
  cached_state_.ptt(state.ptt());

  if (!state.online()) {
    close();
  } else if (!was_online) {
    Q_EMIT rig_online_changed(true);
  }

  if (sequence_number == command_number_) {
    TransceiverState reported {state};
    if (config_) {
      reported.frequency(config_->remove_calibration(reported.frequency()));
      if (reported.tx_frequency()) {
        reported.tx_frequency(config_->remove_calibration(reported.tx_frequency()));
      }
    }
    Q_EMIT rig_update(reported);
  }
}

void RigController::handle_transceiver_failure(QString const& reason)
{
  close();
  Q_EMIT rig_failure(reason);
}

} // namespace forkedjtx
