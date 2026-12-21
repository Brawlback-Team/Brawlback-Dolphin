// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DolphinQt/Config/ControllersDialog.h"

#include <memory>

#include <QDialog>
#include <QDialogButtonBox>
#include <QObject>
#include <QVBoxLayout>

#include "Common/Config/Config.h"
#include "Common/ScopeGuard.h"

#include "Core/HW/GBAPad.h"
#include "Core/HW/GCKeyboard.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/Wiimote.h"

#include "DolphinQt/Config/ControllersPane.h"
#include "DolphinQt/QtUtils/QtUtils.h"
#include "DolphinQt/QtUtils/WindowSystemInfo.h"
#include "DolphinQt/QtUtils/WrapInScrollArea.h"
#include "DolphinQt/Resources.h"
#include "DolphinQt/Settings.h"

#include "InputCommon/InputConfig.h"
#include "UICommon/UICommon.h"

int RunControllersDialog()
{
  auto dialog = std::make_unique<QDialog>();
  dialog->setWindowTitle(QObject::tr("Controllers"));
  dialog->setWindowIcon(Resources::GetAppIcon());

  //to ensure handle is not null
  dialog->createWinId();
  auto handle = dialog->windowHandle();
  UICommon::InitControllers(QtUtils::GetWindowSystemInfo(handle));

  Common::ScopeGuard controller_shutdown([&dialog] {
    // Destroy the dialog (and WiimoteControllersWidget's Bluetooth scan thread) before shutting
    // down controller backends.
    dialog.reset();
    Settings::Instance().UnregisterDevicesChangedCallback();
    UICommon::ShutdownControllers();
  });

  // Defaults won't work reliably without loading and saving the config first
  Wiimote::LoadConfig();
  Wiimote::GetConfig()->SaveConfig();

  Pad::LoadConfig();
  Pad::GetConfig()->SaveConfig();

  Pad::LoadGBAConfig();
  Pad::GetGBAConfig()->SaveConfig();

  Keyboard::LoadConfig();
  Keyboard::GetConfig()->SaveConfig();

  auto* const layout = new QVBoxLayout(dialog.get());
  layout->addWidget(GetWrappedWidget(new ControllersPane));

  auto* const button_box = new QDialogButtonBox(QDialogButtonBox::Ok);
  QObject::connect(button_box, &QDialogButtonBox::accepted, dialog.get(), &QDialog::accept);
  layout->addWidget(button_box);

  QtUtils::AdjustSizeWithinScreen(dialog.get());

  dialog->exec();
  Config::Save();
  return 0;
}
