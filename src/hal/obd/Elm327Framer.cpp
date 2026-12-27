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

#include "Elm327Framer.h"

namespace {
constexpr char kPrompt = '>';
}

bool Elm327Framer::feed(const QByteArray& bytes) {
  m_buffer.append(bytes);
  return m_buffer.contains(kPrompt);
}

QStringList Elm327Framer::takeReply() {
  const int prompt = m_buffer.indexOf(kPrompt);
  if (prompt < 0) {
    return {};
  }

  QStringList lines;
  QByteArray line;
  // A CR or LF ends a line. Anything else, including NUL, that is not part of a
  // line is kept or dropped byte by byte.
  auto endLine = [&lines, &line]() {
    const QString text = QString::fromLatin1(line).trimmed();
    if (!text.isEmpty()) {
      lines.append(text);
    }
    line.clear();
  };
  for (const char c : m_buffer.left(prompt)) {
    if (c == '\r' || c == '\n') {
      endLine();
    } else if (c != '\0') {
      line.append(c);
    }
  }
  endLine();

  m_buffer.remove(0, prompt + 1);
  return lines;
}

void Elm327Framer::clear() {
  m_buffer.clear();
}
