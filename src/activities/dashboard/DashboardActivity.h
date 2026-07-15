#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "activities/Activity.h"

class DashboardActivity final : public Activity {
 public:
  explicit DashboardActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Dashboard", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return true; }

 private:
  enum class State { CHECK_WIFI, DOWNLOADING, DISPLAYING, ERROR };

  struct DashboardPage {
    std::string id;
    std::string title;
    std::string url;
    bool paged = false;
    int pageCount = 1;
  };

  State state = State::CHECK_WIFI;
  std::string dashboardUrl;
  std::string username;
  std::string password;
  std::string statusMessage;
  std::vector<DashboardPage> pages;
  int currentPageIndex = 0;
  int currentImagePage = 1;
  size_t downloadProgress = 0;
  size_t downloadTotal = 0;
  unsigned long lastRefreshMs = 0;
  unsigned long refreshIntervalMs = 5UL * 60UL * 1000UL;

  void checkAndConnectWifi();
  void launchWifiSelection();
  void onWifiSelectionComplete(bool connected);
  bool resolveDashboardEndpoint();
  bool loadDashboardManifest();
  std::string currentImageUrl() const;
  const DashboardPage* currentDashboardPage() const;
  void changeDashboardPage(int delta);
  void changeImagePage(int delta);
  void refreshDashboard(bool manual = false);
  bool drawDashboardBitmap();
  void renderStatusScreen(const char* title, const char* message, bool showRetry);
};
