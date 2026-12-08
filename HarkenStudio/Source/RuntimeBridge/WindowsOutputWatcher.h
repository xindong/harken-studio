#pragma once

namespace harken::studio::bridge::Detail {

void startWindowsOutputWatcher();
void stopWindowsOutputWatcher();
void serviceWindowsOutputChange(bool outputRequested);

}
