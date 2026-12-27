/*
 * Project: Crankshaft
 * This file is part of Crankshaft project.
 * Copyright (C) 2025 OpenCarDev Team
 *
 *  Crankshaft is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  Crankshaft is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with Crankshaft. If not, see <http://www.gnu.org/licenses/>.
 */

#include "UARTTransport.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <iterator>

namespace {

constexpr int kWriteTimeoutMs = 3000;

struct BaudEntry {
  qint32 baud;
  speed_t speed;
};

// The speeds the attached devices use. Any other value is refused rather than rounded.
const BaudEntry kBaudRates[] = {
    {9600, B9600},     {19200, B19200},   {38400, B38400},   {57600, B57600},
    {115200, B115200}, {230400, B230400}, {500000, B500000},
};

bool speedFor(qint32 baud, speed_t& speed) {
  const auto entry = std::find_if(std::begin(kBaudRates), std::end(kBaudRates),
                                  [baud](const BaudEntry& candidate) { return candidate.baud == baud; });
  if (entry == std::end(kBaudRates)) {
    return false;
  }
  speed = entry->speed;
  return true;
}

bool dataBitsFor(quint8 bits, tcflag_t& flag) {
  switch (bits) {
    case 5: flag = CS5; return true;
    case 6: flag = CS6; return true;
    case 7: flag = CS7; return true;
    case 8: flag = CS8; return true;
    default: return false;
  }
}

bool parityFor(const QString& parity, tcflag_t& flags) {
  if (parity == QLatin1String("none")) {
    flags = 0;
  } else if (parity == QLatin1String("even")) {
    flags = PARENB;
  } else if (parity == QLatin1String("odd")) {
    flags = PARENB | PARODD;
  } else {
    return false;
  }
  return true;
}

bool stopBitsFor(quint8 stopBits, tcflag_t& flags) {
  if (stopBits == 1) {
    flags = 0;
  } else if (stopBits == 2) {
    flags = CSTOPB;
  } else {
    return false;
  }
  return true;
}

// Flow control is set on two flags: CRTSCTS for hardware, IXON|IXOFF for software.
bool flowControlFor(const QString& flowControl, tcflag_t& cflag, tcflag_t& iflag) {
  cflag = 0;
  iflag = 0;
  if (flowControl == QLatin1String("none")) {
    return true;
  }
  if (flowControl == QLatin1String("hardware")) {
    cflag = CRTSCTS;
    return true;
  }
  if (flowControl == QLatin1String("software")) {
    iflag = IXON | IXOFF;
    return true;
  }
  return false;
}

}  // namespace

UARTTransport::UARTTransport(const QString& portName, QObject* parent)
    : Transport(parent), m_portName(portName), m_state(TransportState::DISCONNECTED) {
  // Set default configuration
  m_config["port"] = portName;
  m_config["baudRate"] = 9600;
  m_config["dataBits"] = 8;
  m_config["parity"] = "none";
  m_config["stopBits"] = 1;
  m_config["flowControl"] = "none";
}

UARTTransport::~UARTTransport() {
  releaseDevice();
}

QString UARTTransport::getName() const {
  return QString("UART(%1)").arg(m_portName);
}

bool UARTTransport::open() {
  if (isOpen()) {
    return true;
  }

  setState(TransportState::CONNECTING);
  const int fd = ::open(m_portName.toLocal8Bit().constData(),
                        O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    return fail(QString::fromLocal8Bit(std::strerror(errno)));
  }

  m_fd = fd;
  if (!applyTermios()) {
    const QString reason = QString::fromLocal8Bit(std::strerror(errno));
    return fail(QStringLiteral("could not apply serial settings: %1").arg(reason));
  }

  setState(TransportState::CONNECTED);
  emit connected();
  return true;
}

void UARTTransport::close() {
  const bool wasOpen = isOpen();
  releaseDevice();
  setState(TransportState::DISCONNECTED);
  if (wasOpen) {
    emit disconnected();
  }
}

bool UARTTransport::isOpen() const {
  return m_fd >= 0;
}

TransportState UARTTransport::getState() const {
  return m_state;
}

qint64 UARTTransport::write(const QByteArray& data) {
  if (!isOpen()) {
    return -1;
  }

  // The port is non-blocking, so wait with poll() for room to write. A timeout returns the
  // bytes that did go out; the caller compares that with the length it asked for.
  qint64 total = 0;
  while (total < data.size()) {
    pollfd pfd{m_fd, POLLOUT, 0};
    if (poll(&pfd, 1, kWriteTimeoutMs) <= 0) {
      break;
    }
    const ssize_t n = ::write(m_fd, data.constData() + total, data.size() - total);
    if (n < 0) {
      if (errno == EAGAIN || errno == EINTR) {
        continue;
      }
      return -1;
    }
    total += n;
  }
  return total;
}

QByteArray UARTTransport::read(qint64 maxSize) {
  if (!isOpen()) {
    return QByteArray();
  }

  const qint64 want = maxSize > 0 ? maxSize : bytesAvailable();
  if (want <= 0) {
    return QByteArray();
  }

  QByteArray buffer(want, Qt::Uninitialized);
  const ssize_t n = ::read(m_fd, buffer.data(), buffer.size());
  if (n <= 0) {
    return QByteArray();
  }
  buffer.resize(n);
  return buffer;
}

qint64 UARTTransport::bytesAvailable() const {
  if (!isOpen()) {
    return 0;
  }

  int count = 0;
  if (ioctl(m_fd, FIONREAD, &count) != 0) {
    return 0;
  }
  return count;
}

void UARTTransport::flush() {
  if (isOpen()) {
    tcdrain(m_fd);
  }
}

bool UARTTransport::waitForData(int timeoutMs) {
  if (bytesAvailable() > 0) {
    return true;
  }
  if (!isOpen()) {
    return false;
  }

  pollfd pfd{m_fd, POLLIN, 0};
  return poll(&pfd, 1, timeoutMs) > 0 && (pfd.revents & POLLIN) != 0;
}

bool UARTTransport::configure(const QString& key, const QVariant& value) {
  if (key == QLatin1String("port")) {
    if (isOpen()) {
      return false;
    }
    m_portName = value.toString();
    m_config["port"] = m_portName;
    return true;
  }
  if (key == QLatin1String("baudRate")) {
    return setBaudRate(value.toInt());
  }
  if (key == QLatin1String("dataBits")) {
    return setDataBits(value.toUInt());
  }
  if (key == QLatin1String("parity")) {
    return setParity(value.toString());
  }
  if (key == QLatin1String("stopBits")) {
    return setStopBits(value.toUInt());
  }
  if (key == QLatin1String("flowControl")) {
    return setFlowControl(value.toString());
  }
  return false;
}

QVariant UARTTransport::getConfiguration(const QString& key) const {
  return m_config.value(key);
}

bool UARTTransport::setBaudRate(qint32 baudRate) {
  speed_t speed = B0;
  return speedFor(baudRate, speed) && store(QStringLiteral("baudRate"), baudRate);
}

bool UARTTransport::setDataBits(quint8 dataBits) {
  tcflag_t flag = 0;
  return dataBitsFor(dataBits, flag) && store(QStringLiteral("dataBits"), dataBits);
}

bool UARTTransport::setParity(const QString& parity) {
  tcflag_t flags = 0;
  return parityFor(parity, flags) && store(QStringLiteral("parity"), parity);
}

bool UARTTransport::setStopBits(quint8 stopBits) {
  tcflag_t flags = 0;
  return stopBitsFor(stopBits, flags) && store(QStringLiteral("stopBits"), stopBits);
}

bool UARTTransport::setFlowControl(const QString& flowControl) {
  tcflag_t cflag = 0;
  tcflag_t iflag = 0;
  return flowControlFor(flowControl, cflag, iflag) &&
         store(QStringLiteral("flowControl"), flowControl);
}

bool UARTTransport::store(const QString& key, const QVariant& value) {
  const QVariant previous = m_config.value(key);
  m_config[key] = value;
  // A setting changed on an open port takes effect at once. If the device refuses it, the
  // old value is restored, so the stored configuration matches what the port is using.
  if (isOpen() && !applyTermios()) {
    m_config[key] = previous;
    return false;
  }
  return true;
}

bool UARTTransport::applyTermios() {
  if (m_fd < 0) {
    return false;
  }

  speed_t speed = B0;
  tcflag_t dataBits = 0;
  tcflag_t parity = 0;
  tcflag_t stopBits = 0;
  tcflag_t flowCflag = 0;
  tcflag_t flowIflag = 0;
  if (!speedFor(m_config.value("baudRate").toInt(), speed) ||
      !dataBitsFor(m_config.value("dataBits").toUInt(), dataBits) ||
      !parityFor(m_config.value("parity").toString(), parity) ||
      !stopBitsFor(m_config.value("stopBits").toUInt(), stopBits) ||
      !flowControlFor(m_config.value("flowControl").toString(), flowCflag, flowIflag)) {
    errno = EINVAL;
    return false;
  }

  termios tio{};
  if (tcgetattr(m_fd, &tio) != 0) {
    return false;
  }

  // Raw mode: no echo, no line editing, no signal keys, no CR or LF translation.
  cfmakeraw(&tio);
  cfsetispeed(&tio, speed);
  cfsetospeed(&tio, speed);
  tio.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS);
  tio.c_cflag |= dataBits | parity | stopBits | flowCflag | CLOCAL | CREAD;
  tio.c_iflag &= ~(IXON | IXOFF);
  tio.c_iflag |= flowIflag;
  tio.c_cc[VMIN] = 0;
  tio.c_cc[VTIME] = 0;

  return tcsetattr(m_fd, TCSANOW, &tio) == 0;
}

void UARTTransport::releaseDevice() {
  if (m_fd >= 0) {
    ::close(m_fd);
    m_fd = -1;
  }
}

void UARTTransport::setState(TransportState state) {
  if (m_state == state) {
    return;
  }
  m_state = state;
  emit stateChanged(state);
}

bool UARTTransport::fail(const QString& reason) {
  releaseDevice();
  setState(TransportState::ERROR);
  emit errorOccurred(reason);
  return false;
}
