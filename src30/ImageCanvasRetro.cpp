// ImageWalker by Zac Walker
// The canvas's own view of what is neither a photo nor a video, as Diffractor shows it: a Commodore 64's listing and the
// machine running it, a SID tune's or a tracker module's panel over the player's controls, and any other file's head as
// text or a hex dump. RetroView draws them; this is where the canvas shows them, hands them keys and its player's place.

#include "ImageCanvas.h"
#include "MediaPlayer.h"
#include "RetroView.h"
#include "Theme.h"

#include <algorithm>

namespace iw
{
	void ImageCanvas::create_retro()
	{
		const std::weak_ptr alive = alive_;
		RetroView::Events events;
		events.invalidate = [this, alive]
		{
			if (!alive.expired()) invalidate();
		};
		events.chooseSong = [this, alive](int)
		{
			if (alive.expired() || !player_) return;
			// The tune chosen is another stream of the file, which the player opens where the last one was playing.
			const bool playing = player_->status().state == media::PlaybackState::playing;
			stop_media();
			open_player(playing);
			invalidate_image_pane();
		};
		events.machineChanged = [this, alive]
		{
			if (alive.expired()) return;
			update_screen_saver();
			invalidate();
		};
		events.audioDevice = [this]
		{
			return playback_.audioOutput;
		};
		events.volume = [this]
		{
			return playback_.muted ? 0.0 : std::clamp(playback_.volume, 0, 100) / 100.0;
		};
		retro_ = std::make_unique<RetroView>(std::move(events));
		retro_->attach(frame_);
	}

	void ImageCanvas::show_retro()
	{
		if (!retro_) return;
		// A comparison or a collage shows two items or more, which this view never does.
		retro_->show(path_, displayedKind_);
	}

	bool ImageCanvas::retro_in_place() const
	{
		return retro_ && retro_->in_place() && !collage_active() && !comparison_active();
	}

	bool ImageCanvas::machine_key(const char32_t key, const ::platform::key_state keys)
	{
		return retro_ && frame_ && frame_->has_focus() && retro_->machine_key(key, keys);
	}

	bool ImageCanvas::machine_running() const
	{
		return retro_ && retro_->machine_running();
	}

	void ImageCanvas::paint_retro(const ui::CanvasRenderer& renderer, const app::recti bounds) const
	{
		auto* const dc = renderer.context();
		if (!dc || !retro_ || bounds.is_empty()) return;
		retro_->layout(*dc, bounds);
		retro_->render(*dc);
	}

	bool ImageCanvas::paint_retro_tune(const ui::CanvasRenderer& renderer) const
	{
		if (!retro_ || !retro_->tune() || mediaPicture_.is_empty()) return false;
		// A tune that cannot be played says why, as any sound does.
		if (player_ && player_->status().state == media::PlaybackState::error) return false;
		paint_retro(renderer, mediaPicture_);
		return true;
	}

	void ImageCanvas::tick_retro()
	{
		if (!retro_) return;
		if (retro_->tune() && player_)
		{
			const auto& status = player_->status();
			retro_->playback(static_cast<double>(status.position) / static_cast<double>(media::ticksPerSecond),
			                 status.state == media::PlaybackState::playing);
		}
		retro_->tick();
	}
}
