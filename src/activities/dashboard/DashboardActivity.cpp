#include "DashboardActivity.h"

#include <ArduinoJson.h>
#include <Arduino.h>
#include <Bitmap.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <WiFi.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

#include "CrossPointSettings.h"
#include "OpdsServerStore.h"
#include "activities/network/WifiSelectionActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/HttpDownloader.h"
#include "util/UrlUtils.h"

namespace {
constexpr const char* DASHBOARD_BMP_PATH = "/.crosspoint/dashboard.bmp";
constexpr const char* DASHBOARD_TMP_PATH = "/.crosspoint/dashboard.tmp.bmp";
constexpr unsigned long DEFAULT_REFRESH_INTERVAL_MS = 5UL * 60UL * 1000UL;
constexpr int DOWNLOAD_PROGRESS_STEP_PERCENT = 10;

bool endsWith(const std::string& value, const char* suffix) {
  const std::string ending(suffix);
  return value.size() >= ending.size() && value.compare(value.size() - ending.size(), ending.size(), ending) == 0;
}

std::string lowerCopy(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string trimCopy(std::string value) {
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
    value.pop_back();
  }
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) {
    value.erase(value.begin());
  }
  return value;
}

bool looksLikeDashboardServer(const OpdsServer& server) {
  const std::string name = lowerCopy(server.name);
  const std::string url = lowerCopy(server.url);
  return name.find("dashboard") != std::string::npos || name.find("remote image") != std::string::npos ||
         url.find("/x3/opds") != std::string::npos;
}

bool isDirectImageUrl(const std::string& url) {
  const std::string lower = lowerCopy(url);
  return lower.find(".bmp") != std::string::npos;
}

std::string deriveDashboardUrl(std::string url) {
  url = trimCopy(url);
  while (!url.empty() && url.back() == '/') {
    url.pop_back();
  }

  if (isDirectImageUrl(url) || endsWith(lowerCopy(url), ".json")) {
    return url;
  }
  if (endsWith(url, "/x3/opds")) {
    url.replace(url.size() - 8, 8, "/x3/dashboard.json");
    return url;
  }
  if (endsWith(url, "/opds")) {
    url.replace(url.size() - 5, 5, "/dashboard.json");
    return url;
  }
  if (!url.empty() && url.back() != '/') {
    url += "/";
  }
  url += "dashboard.json";
  return url;
}

std::string configuredDashboardUrl() {
  return trimCopy(SETTINGS.dashboardUrl);
}

std::string replacePageToken(std::string url, const int page) {
  const std::string token = "{page}";
  const size_t pos = url.find(token);
  if (pos != std::string::npos) {
    url.replace(pos, token.size(), std::to_string(page));
    return url;
  }

  if (url.find('?') == std::string::npos) {
    url += "?page=";
  } else {
    url += "&page=";
  }
  url += std::to_string(page);
  return url;
}
}  // namespace

void DashboardActivity::onEnter() {
  Activity::onEnter();
  state = State::CHECK_WIFI;
  statusMessage = "Checking WiFi";
  downloadProgress = downloadTotal = 0;
  requestUpdate();
  checkAndConnectWifi();
}

void DashboardActivity::onExit() {
  Activity::onExit();
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    WiFi.mode(WIFI_OFF);
  }
}

void DashboardActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    activityManager.goHome(HomeMenuItem::DASHBOARD);
    return;
  }

  if (state == State::DISPLAYING) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      refreshDashboard(true);
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Left)) {
      changeDashboardPage(-1);
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
      changeDashboardPage(1);
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Up)) {
      changeImagePage(-1);
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Down)) {
      changeImagePage(1);
      return;
    }

    const unsigned long now = millis();
    if (lastRefreshMs == 0 || now - lastRefreshMs >= refreshIntervalMs) {
      refreshDashboard();
      return;
    }
  } else if (state == State::ERROR && mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    checkAndConnectWifi();
  }
}

void DashboardActivity::render(RenderLock&&) {
  if (state == State::DISPLAYING && drawDashboardBitmap()) {
    return;
  }

  if (state == State::DOWNLOADING) {
    renderStatusScreen("Dashboard", statusMessage.c_str(), false);
  } else if (state == State::ERROR) {
    renderStatusScreen("Dashboard", statusMessage.c_str(), true);
  } else {
    renderStatusScreen("Dashboard", statusMessage.c_str(), false);
  }
}

void DashboardActivity::checkAndConnectWifi() {
  if (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0)) {
    refreshDashboard();
    return;
  }
  launchWifiSelection();
}

void DashboardActivity::launchWifiSelection() {
  state = State::CHECK_WIFI;
  statusMessage = "Connecting WiFi";
  requestUpdate();

  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
                         [this](const ActivityResult& result) { onWifiSelectionComplete(!result.isCancelled); });
}

void DashboardActivity::onWifiSelectionComplete(const bool connected) {
  if (connected) {
    refreshDashboard();
    return;
  }

  state = State::ERROR;
  statusMessage = "WiFi connection failed";
  requestUpdate();
}

bool DashboardActivity::resolveDashboardEndpoint() {
  const std::string configuredUrl = configuredDashboardUrl();
  if (!configuredUrl.empty()) {
    dashboardUrl = deriveDashboardUrl(configuredUrl);
    username.clear();
    password.clear();
    return true;
  }

  const auto& servers = OPDS_STORE.getServers();
  const OpdsServer* selected = nullptr;

  for (const auto& server : servers) {
    if (looksLikeDashboardServer(server)) {
      selected = &server;
      break;
    }
  }
  if (!selected && servers.size() == 1) {
    selected = &servers[0];
  }

  if (selected && !selected->url.empty()) {
    dashboardUrl = deriveDashboardUrl(selected->url);
    username = selected->username;
    password = selected->password;
  } else {
    dashboardUrl.clear();
  }

  return !dashboardUrl.empty();
}

const DashboardActivity::DashboardPage* DashboardActivity::currentDashboardPage() const {
  if (currentPageIndex < 0 || currentPageIndex >= static_cast<int>(pages.size())) {
    return nullptr;
  }
  return &pages[currentPageIndex];
}

std::string DashboardActivity::currentImageUrl() const {
  const DashboardPage* page = currentDashboardPage();
  if (!page) return "";
  if (!page->paged) return page->url;
  return replacePageToken(page->url, currentImagePage);
}

bool DashboardActivity::loadDashboardManifest() {
  const std::string selectedId =
      currentPageIndex >= 0 && currentPageIndex < static_cast<int>(pages.size()) ? pages[currentPageIndex].id : "";

  if (isDirectImageUrl(dashboardUrl)) {
    pages = {DashboardPage{"status", "Status", dashboardUrl, false, 1}};
    currentPageIndex = 0;
    currentImagePage = 1;
    refreshIntervalMs = DEFAULT_REFRESH_INTERVAL_MS;
    return true;
  }

  std::string manifestJson;
  if (!HttpDownloader::fetchUrl(dashboardUrl, manifestJson, username, password)) {
    statusMessage = "Dashboard manifest failed";
    return false;
  }

  JsonDocument doc;
  const DeserializationError error = deserializeJson(doc, manifestJson);
  if (error) {
    LOG_ERR("DASH", "Manifest JSON parse error: %s", error.c_str());
    statusMessage = "Dashboard manifest invalid";
    return false;
  }

  refreshIntervalMs = DEFAULT_REFRESH_INTERVAL_MS;
  const int refreshSeconds = doc["refresh_seconds"] | 0;
  if (refreshSeconds > 0) {
    refreshIntervalMs = static_cast<unsigned long>(refreshSeconds) * 1000UL;
  }

  std::vector<DashboardPage> loadedPages;
  JsonArrayConst pageArray = doc["pages"].as<JsonArrayConst>();
  for (JsonObjectConst item : pageArray) {
    const char* rawUrl = item["url"] | "";
    if (!rawUrl || rawUrl[0] == '\0') continue;

    const char* rawId = item["id"] | "";
    const char* rawTitle = item["title"] | "";
    const char* rawType = item["type"] | "";
    const int rawPageCount = item["page_count"] | 1;
    std::string pageUrl = UrlUtils::buildUrl(dashboardUrl, rawUrl);
    const bool paged = std::string(rawType) == "paged_image" || pageUrl.find("{page}") != std::string::npos ||
                       rawPageCount > 1;

    DashboardPage page;
    page.id = rawId && rawId[0] != '\0' ? rawId : rawTitle;
    if (page.id.empty()) page.id = "page";
    page.title = rawTitle && rawTitle[0] != '\0' ? rawTitle : page.id;
    page.url = pageUrl;
    page.paged = paged;
    page.pageCount = std::max(1, rawPageCount);
    loadedPages.push_back(page);
  }

  if (loadedPages.empty()) {
    statusMessage = "Dashboard has no pages";
    return false;
  }

  pages = loadedPages;

  int selectedIndex = -1;
  if (!selectedId.empty()) {
    for (int i = 0; i < static_cast<int>(pages.size()); ++i) {
      if (pages[i].id == selectedId) {
        selectedIndex = i;
        break;
      }
    }
  }

  if (selectedIndex < 0) {
    const char* defaultPage = doc["default_page"] | "";
    for (int i = 0; defaultPage && defaultPage[0] != '\0' && i < static_cast<int>(pages.size()); ++i) {
      if (pages[i].id == defaultPage) {
        selectedIndex = i;
        break;
      }
    }
  }

  currentPageIndex = selectedIndex >= 0 ? selectedIndex : std::min(currentPageIndex, static_cast<int>(pages.size()) - 1);
  if (currentPageIndex < 0) currentPageIndex = 0;
  currentImagePage = std::max(1, std::min(currentImagePage, pages[currentPageIndex].pageCount));
  return true;
}

void DashboardActivity::changeDashboardPage(const int delta) {
  if (pages.size() <= 1) return;
  currentPageIndex += delta;
  if (currentPageIndex < 0) {
    currentPageIndex = static_cast<int>(pages.size()) - 1;
  } else if (currentPageIndex >= static_cast<int>(pages.size())) {
    currentPageIndex = 0;
  }
  currentImagePage = 1;
  refreshDashboard(true);
}

void DashboardActivity::changeImagePage(const int delta) {
  const DashboardPage* page = currentDashboardPage();
  if (!page || page->pageCount <= 1) return;
  const int nextPage = std::max(1, std::min(currentImagePage + delta, page->pageCount));
  if (nextPage == currentImagePage) return;
  currentImagePage = nextPage;
  refreshDashboard(true);
}

void DashboardActivity::refreshDashboard(const bool manual) {
  if (!resolveDashboardEndpoint()) {
    state = State::ERROR;
    statusMessage = "No dashboard URL";
    requestUpdate();
    return;
  }

  state = State::DOWNLOADING;
  statusMessage = manual ? "Refreshing dashboard" : "Updating dashboard";
  downloadProgress = downloadTotal = 0;
  requestUpdate(true);

  if (!loadDashboardManifest()) {
    if (Storage.exists(DASHBOARD_BMP_PATH)) {
      state = State::DISPLAYING;
    } else {
      state = State::ERROR;
    }
    requestUpdate();
    return;
  }

  const std::string imageUrl = currentImageUrl();
  if (imageUrl.empty()) {
    state = State::ERROR;
    statusMessage = "No dashboard image";
    requestUpdate();
    return;
  }

  int lastRenderedPercent = -1;
  const auto result = HttpDownloader::downloadToFile(
      imageUrl, DASHBOARD_TMP_PATH,
      [this, &lastRenderedPercent](const size_t downloaded, const size_t total) {
        downloadProgress = downloaded;
        downloadTotal = total;
        const int percent = total > 0 ? static_cast<int>(static_cast<uint64_t>(downloaded) * 100 / total) : 0;
        if (lastRenderedPercent < 0 || percent >= lastRenderedPercent + DOWNLOAD_PROGRESS_STEP_PERCENT ||
            percent >= 100) {
          lastRenderedPercent = percent;
          requestUpdate(true);
        }
      },
      nullptr, username, password);

  if (result != HttpDownloader::OK) {
    Storage.remove(DASHBOARD_TMP_PATH);
    if (Storage.exists(DASHBOARD_BMP_PATH)) {
      state = State::DISPLAYING;
    } else {
      state = State::ERROR;
      statusMessage = "Dashboard download failed";
    }
    requestUpdate();
    return;
  }

  if (Storage.exists(DASHBOARD_BMP_PATH)) {
    Storage.remove(DASHBOARD_BMP_PATH);
  }
  if (!Storage.rename(DASHBOARD_TMP_PATH, DASHBOARD_BMP_PATH)) {
    Storage.remove(DASHBOARD_TMP_PATH);
    state = State::ERROR;
    statusMessage = "Could not save dashboard";
    requestUpdate();
    return;
  }

  lastRefreshMs = millis();
  state = State::DISPLAYING;
  requestUpdate();
}

bool DashboardActivity::drawDashboardBitmap() {
  HalFile file;
  if (!Storage.openFileForRead("DASH", DASHBOARD_BMP_PATH, file)) {
    statusMessage = "Could not open dashboard";
    state = State::ERROR;
    return false;
  }

  Bitmap bitmap(file, true);
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();

  if (bitmap.parseHeaders() != BmpReaderError::Ok) {
    file.close();
    statusMessage = "Invalid dashboard BMP";
    state = State::ERROR;
    return false;
  }

  int x = 0;
  int y = 0;
  if (bitmap.getWidth() > pageWidth || bitmap.getHeight() > pageHeight) {
    const float ratio = static_cast<float>(bitmap.getWidth()) / static_cast<float>(bitmap.getHeight());
    const float screenRatio = static_cast<float>(pageWidth) / static_cast<float>(pageHeight);

    if (ratio > screenRatio) {
      y = std::round((static_cast<float>(pageHeight) - static_cast<float>(pageWidth) / ratio) / 2);
    } else {
      x = std::round((static_cast<float>(pageWidth) - static_cast<float>(pageHeight) * ratio) / 2);
    }
  } else {
    x = (pageWidth - bitmap.getWidth()) / 2;
    y = (pageHeight - bitmap.getHeight()) / 2;
  }

  renderer.clearScreen();
  renderer.drawBitmap(bitmap, x, y, pageWidth, pageHeight, 0, 0);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  file.close();
  return true;
}

void DashboardActivity::renderStatusScreen(const char* title, const char* message, const bool showRetry) {
  renderer.clearScreen();

  auto& theme = UITheme::getInstance();
  auto metrics = theme.getMetrics();
  Rect screen = theme.getScreenSafeArea(renderer, true, false);

  GUI.drawHeader(renderer, Rect{screen.x, screen.y + metrics.topPadding, screen.width, metrics.headerHeight}, title);

  const auto height = renderer.getLineHeight(UI_10_FONT_ID);
  const auto top = screen.y + (screen.height - height) / 2;
  UITheme::drawCenteredText(renderer, screen, UI_10_FONT_ID, top, message);

  if (downloadTotal > 0) {
    GUI.drawProgressBar(renderer, Rect{50, top + 42, renderer.getScreenWidth() - 100, 20}, downloadProgress,
                        downloadTotal);
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), showRetry ? tr(STR_RETRY) : "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
