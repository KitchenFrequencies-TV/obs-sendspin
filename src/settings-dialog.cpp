/*
obs-sendspin: stream OBS audio to Sendspin clients
Copyright (C) 2026 guilhermewolf

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "settings-dialog.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QNetworkInterface>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include "sendspin-plugin.hpp"

namespace {

QString tr_text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

class SettingsDialog : public QDialog {
public:
	explicit SettingsDialog(QWidget *parent) : QDialog(parent)
	{
		setWindowTitle(tr_text("Sendspin.Settings.Title"));
		setMinimumWidth(460);

		enabled_ = new QCheckBox(tr_text("Sendspin.Settings.Enabled"));
		name_ = new QLineEdit;
		name_->setMaxLength(63);
		port_ = new QSpinBox;
		port_->setRange(1, 65535);
		track_ = new QComboBox;
		for (int i = 1; i <= MAX_AUDIO_MIXES; i++)
			track_->addItem(tr_text("Sendspin.Settings.Track").arg(i));
		lead_ = new QSpinBox;
		lead_->setRange(50, 5000);
		lead_->setSingleStep(50);
		lead_->setSuffix(" ms");
		lead_->setToolTip(tr_text("Sendspin.Settings.Latency.Tooltip"));
		mdns_ = new QCheckBox(tr_text("Sendspin.Settings.Mdns"));

		auto *form = new QFormLayout;
		form->addRow(enabled_);
		form->addRow(tr_text("Sendspin.Settings.Name"), name_);
		form->addRow(tr_text("Sendspin.Settings.Port"), port_);
		form->addRow(tr_text("Sendspin.Settings.AudioTrack"), track_);
		form->addRow(tr_text("Sendspin.Settings.Latency"), lead_);
		form->addRow(mdns_);

		status_ = new QLabel;
		status_->setWordWrap(true);
		status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
		clients_ = new QListWidget;
		clients_->setMinimumHeight(90);
		auto *status_box = new QGroupBox(tr_text("Sendspin.Settings.Status"));
		auto *status_layout = new QVBoxLayout(status_box);
		status_layout->addWidget(status_);
		status_layout->addWidget(new QLabel(tr_text("Sendspin.Settings.Clients")));
		status_layout->addWidget(clients_);

		auto *buttons =
			new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
		connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this] { apply(); });
		connect(buttons, &QDialogButtonBox::accepted, this, [this] {
			if (apply())
				accept();
		});
		connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

		auto *layout = new QVBoxLayout(this);
		layout->addLayout(form);
		layout->addWidget(status_box);
		layout->addWidget(buttons);

		timer_ = new QTimer(this);
		timer_->setInterval(1000);
		connect(timer_, &QTimer::timeout, this, [this] { refresh_status(); });
	}

	void load()
	{
		PluginSettings s = plugin_settings();
		enabled_->setChecked(s.enabled);
		name_->setText(QString::fromStdString(s.name));
		port_->setValue(s.port);
		track_->setCurrentIndex(s.mix);
		lead_->setValue(s.lead_ms);
		mdns_->setChecked(s.mdns);
		refresh_status();
	}

protected:
	void showEvent(QShowEvent *event) override
	{
		QDialog::showEvent(event);
		timer_->start();
	}
	void hideEvent(QHideEvent *event) override
	{
		timer_->stop();
		QDialog::hideEvent(event);
	}

private:
	bool apply()
	{
		PluginSettings s;
		s.enabled = enabled_->isChecked();
		s.name = name_->text().trimmed().toStdString();
		if (s.name.empty())
			s.name = "OBS";
		s.port = port_->value();
		s.mix = track_->currentIndex();
		s.lead_ms = lead_->value();
		s.mdns = mdns_->isChecked();
		std::string error;
		bool ok = plugin_apply_settings(s, error);
		refresh_status();
		return ok;
	}

	void refresh_status()
	{
		PluginSettings s = plugin_settings();
		if (plugin_server_running()) {
			QStringList urls;
			for (const QHostAddress &addr : QNetworkInterface::allAddresses()) {
				if (addr.protocol() != QAbstractSocket::IPv4Protocol || addr.isLoopback())
					continue;
				urls << QString("ws://%1:%2/sendspin").arg(addr.toString()).arg(s.port);
			}
			status_->setText(tr_text("Sendspin.Status.Running") + "\n" + urls.join("\n"));
		} else if (!s.enabled) {
			status_->setText(tr_text("Sendspin.Status.Disabled"));
		} else {
			status_->setText(tr_text("Sendspin.Status.Error") + " " +
					 QString::fromStdString(plugin_last_error()));
		}

		clients_->clear();
		for (const auto &c : plugin_clients()) {
			QString line = QString("%1 (%2)").arg(QString::fromStdString(c.name),
							      QString::fromStdString(c.address));
			line += " - " + (c.streaming ? QString::fromStdString(c.format)
						     : tr_text("Sendspin.Status.Connecting"));
			clients_->addItem(line);
		}
	}

	QCheckBox *enabled_;
	QLineEdit *name_;
	QSpinBox *port_;
	QComboBox *track_;
	QSpinBox *lead_;
	QCheckBox *mdns_;
	QLabel *status_;
	QListWidget *clients_;
	QTimer *timer_;
};

SettingsDialog *g_dialog = nullptr; // owned by the OBS main window

} // namespace

void settings_dialog_register()
{
	auto *action = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction(obs_module_text("Sendspin.Menu")));
	QObject::connect(action, &QAction::triggered, [] {
		if (!g_dialog) {
			auto *main_window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
			g_dialog = new SettingsDialog(main_window);
		}
		g_dialog->load();
		g_dialog->show();
		g_dialog->raise();
		g_dialog->activateWindow();
	});
}
