/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
 *
 * Strawberry is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Strawberry is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#ifndef NETWORKPROXYFACTORY_H
#define NETWORKPROXYFACTORY_H

#include "config.h"

#include <QtGlobal>
#include <QMutex>
#include <QList>
#include <QString>
#include <QStringList>
#include <QNetworkProxy>
#include <QNetworkProxyFactory>

#include "constants/networkproxysettings.h"

class NetworkProxyFactory : public QNetworkProxyFactory {

  friend class NetworkProxyFactoryEnvironmentTest;

 public:
  static NetworkProxyFactory *Instance();

  void ReloadSettings();
  QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery &query) override;

  static QNetworkProxy ProxyFromUrl(const QString &url_str);

  static QNetworkProxy ProxyFromUrls(const QStringList &urls);

  static int QueryPort(const QNetworkProxyQuery &query);

  static bool HostMatchesNoProxy(const QString &host, const int port, const QString &no_proxy);

 private:
  explicit NetworkProxyFactory();

  static QString QueryScheme(const QNetworkProxyQuery &query);

  static NetworkProxyFactory *sInstance;

  QMutex mutex_;

  NetworkProxySettings::Mode mode_;
  QNetworkProxy::ProxyType type_;
  QString hostname_;
  quint64 port_;
  bool use_authentication_;
  QString username_;
  QString password_;

#ifdef Q_OS_LINUX
  QNetworkProxy env_proxy_;
  QNetworkProxy env_https_proxy_;
  QString env_no_proxy_;
#endif
};

#endif  // NETWORKPROXYFACTORY_H
