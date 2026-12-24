#ifndef RIG_CONTROLLER_HPP_
#define RIG_CONTROLLER_HPP_

#include <QObject>
#include <QVector>
#include <QMetaObject>
#include <QString>

#include "Radio.hpp"
#include "EngineConfig.hpp"
#include "Transceiver/Transceiver.hpp"
#include "Transceiver/TransceiverFactory.hpp"

class QThread;

namespace forkedjtx {

// Headless rig lifecycle & CAT/PTT controller extracted from Configuration::impl.
// Owns the worker QThread and Transceiver instance with zero GUI dependencies.
class RigController final : public QObject
{
  Q_OBJECT

public:
  using Frequency = Radio::Frequency;
  using MODE = Transceiver::MODE;
  using TransceiverState = Transceiver::TransceiverState;

  explicit RigController(EngineConfig const * config, QObject * parent = nullptr);
  ~RigController() override;

  bool is_online() const { return rig_active_ && cached_state_.online(); }
  int resolution() const { return rig_resolution_; }
  TransceiverState const& cached_state() const { return cached_state_; }
  TransceiverFactory const& factory() const { return factory_; }

public Q_SLOTS:
  bool open(bool force = false);
  void close();

  void set_frequency(Frequency f);
  void set_tx_frequency(Frequency f);
  void set_mode(MODE m);
  void set_ptt(bool on);

Q_SIGNALS:
  void rig_update(Transceiver::TransceiverState const& state);
  void rig_failure(QString const& reason);
  void rig_online_changed(bool online);
  void rig_resolution_changed(int resolution);

  // Internal cross-thread signals to Transceiver worker
  void start_transceiver(unsigned sequence_number);
  void set_transceiver(Transceiver::TransceiverState const& state, unsigned sequence_number);
  void stop_transceiver();

private Q_SLOTS:
  void handle_transceiver_update(Transceiver::TransceiverState const& state, unsigned sequence_number);
  void handle_transceiver_failure(QString const& reason);

private:
  void apply_configured_mode();

  EngineConfig const * config_;
  QThread * worker_thread_;
  TransceiverFactory factory_;
  TransceiverFactory::ParameterPack active_params_;
  TransceiverState cached_state_;
  QVector<QMetaObject::Connection> rig_connections_;
  int rig_resolution_ {0};
  bool rig_active_ {false};
  unsigned command_number_ {0};
};

} // namespace forkedjtx

#endif // RIG_CONTROLLER_HPP_
