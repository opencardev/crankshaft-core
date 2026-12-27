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

#pragma once

#include <QByteArray>
#include <QStringList>

/**
 * @brief Splits the adapter's byte stream into replies
 *
 * An ELM327 reply ends with the '>' prompt. Lines inside a reply end with CR, and the
 * adapter may also send LF. NUL bytes can appear in the stream (ELM327 datasheet, p.9),
 * so they are dropped. Bytes after a prompt stay buffered for the next reply.
 *
 * This only splits the stream. It does not interpret the adapter's replies.
 */
class Elm327Framer {
 public:
  /**
   * @brief Adds bytes from the adapter
   * @return true once a prompt is buffered, so takeReply() has a complete reply
   */
  bool feed(const QByteArray& bytes);

  /**
   * @brief Removes the first complete reply and returns its lines
   *
   * Empty lines are dropped. Returns an empty list if no prompt is buffered.
   */
  QStringList takeReply();

  /**
   * @brief Drops all buffered bytes, for example before a new command is sent
   */
  void clear();

 private:
  QByteArray m_buffer;
};
