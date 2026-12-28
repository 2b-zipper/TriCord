#ifndef FORUM_SCREEN_H
#define FORUM_SCREEN_H

#include "discord/types.h"
#include "ui/screen_manager.h"
#include <memory>
#include <string>
#include <vector>

namespace UI {

class ForumScreen : public Screen {
  public:
	ForumScreen(const std::string &channelId, const std::string &channelName);
	~ForumScreen();

	void onEnter() override;
	void onExit() override;
	void update() override;
	void renderTop(C3D_RenderTarget *target) override;
	void renderBottom(C3D_RenderTarget *target) override;

  private:
	std::string channelId;
	std::string channelName;
	std::string truncatedChannelName;
	std::string channelTopic;
	int channelType = 15;
	std::string guildId;
	struct ThreadInfo {
		Discord::Channel channel;
		mutable std::string cachedDisplayName;
		mutable u32 cachedNameColor = 0;
		mutable bool authorResolved = false;
		mutable std::string truncatedTitle;
		mutable float cachedTitleW = -1.0f;
		mutable std::string truncatedPreview;
		mutable float cachedPreviewW = -1.0f;
	};
	std::vector<ThreadInfo> threads;
	std::vector<float> cardYs;
	std::vector<float> cardHeights;
	int activeThreadCount;
	int selectedIndex;
	float scrollY = 0.0f;
	float contentHeight = 0.0f;
	float archiveHeaderY = -1.0f;

	int repeatTimer;
	u32 lastKey;
	static const int REPEAT_DELAY_INITIAL = 30;
	static const int REPEAT_DELAY_CONTINUOUS = 6;

	bool isLoading;
	std::shared_ptr<bool> aliveToken;

	float bottomScrollY = 0.0f;
	touchPosition lastTouch = {0, 0};
	bool isDraggingBottom = false;

	void fetchThreads();
	void rebuildLayout();
	void ensureSelectionVisible();
	void renderThreadCard(int index, float y, float h);

	static constexpr float HEADER_H = 26.0f;
	static constexpr float CARD_X = 10.0f;
	static constexpr float CARD_WIDTH = 374.0f;
	static constexpr float CARD_HEIGHT_FULL = 62.0f;
	static constexpr float CARD_HEIGHT_COMPACT = 44.0f;
	static constexpr float CARD_GAP = 6.0f;
};

} // namespace UI

#endif // FORUM_SCREEN_H
