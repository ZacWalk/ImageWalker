// ImageWalker by Zac Walker
// Tracker modules - MOD, XM, S3M, IT and the rest libopenmpt reads - played as Diffractor plays them: rendered directly
// by libopenmpt as the player reads them, placed at any sample exactly, with what each moment of the patterns shows
// published beside the samples for the tracker display to draw. The display reads those snapshots, never the decoder.

#pragma once

#include "RenderedAudio.h"

#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace iw::media
{
	inline constexpr int trackerSampleRate = 48000;
	inline constexpr int trackerHighestNote = 120;

	// Whether a file's extension is one of the tracker formats ImageWalker plays.
	bool is_tracker_extension(std::wstring_view extension);

	// How a module's patterns play a sample or instrument bank entry: note count, pitch range and channels.
	struct TrackerBankUse
	{
		int notes{};
		int lowest{};
		int highest{};
		int channels{};
	};

	// The module, from its header and its patterns.
	struct TrackerDetails
	{
		std::string title;
		std::string artist;
		std::string type;
		std::string tracker;
		std::string message;
		// One of the module's pattern cells as libopenmpt writes it, which sizes the pattern grid.
		std::string cell;
		std::vector<std::string> channels;
		std::vector<bool> emptyChannels;
		std::vector<std::string> samples;
		std::vector<std::string> instruments;
		std::vector<TrackerBankUse> sampleUse;
		std::vector<TrackerBankUse> instrumentUse;
		int orders{};
		int patterns{};
		double duration{};
	};

	// The channels the listener has silenced: a solo silences every other channel and takes precedence over the mutes.
	struct TrackerMix
	{
		std::vector<bool> muted;
		int solo{-1};

		bool is_silent(const int channel) const
		{
			return solo >= 0 ? channel != solo
			                 : channel >= 0 && static_cast<size_t>(channel) < muted.size() && muted[channel];
		}

		friend bool operator==(const TrackerMix&, const TrackerMix&) = default;
	};

	struct TrackerCell
	{
		std::string text;
		// libopenmpt's highlight of each character: what the character is - a note, an instrument, an effect.
		std::string highlight;
	};

	struct TrackerPattern
	{
		int index{};
		int rows{};
		int channels{};
		std::vector<TrackerCell> cells;
	};

	// One moment of the module: where it is in the order list and its pattern, how far through the row, its speed and
	// tempo, each channel's level, and the pattern playing.
	struct TrackerFrame
	{
		int order{};
		int row{};
		double rowProgress{};
		int speed{};
		double tempo{};
		std::vector<float> levels;
		std::shared_ptr<const TrackerPattern> pattern;
		std::shared_ptr<const TrackerPattern> previousPattern;
		int previousRow{};
		std::shared_ptr<const TrackerPattern> nextPattern;
	};

	class TrackerRender final : public RenderedAudio<float>
	{
	public:
		explicit TrackerRender(std::filesystem::path path);
		~TrackerRender() override;

		bool load() override;
		int sample_rate() const override { return trackerSampleRate; }
		int channels() const override { return 2; }
		std::uint64_t sample_count() const override;
		size_t read(std::uint64_t first, float* out, size_t count) override;
		::core::file_path path() const override;

		// Null until it has loaded.
		std::shared_ptr<const TrackerDetails> details() const;
		// The moment a playback position shows: false where nothing has been rendered for it.
		bool frame_at(double seconds, TrackerFrame& out) const;
		// Rises with each snapshot published, so a display knows when to draw again.
		std::uint64_t revision() const;
		// Takes effect with the next samples rendered.
		void mix(const TrackerMix& mix);
		TrackerMix mix() const;

	private:
		struct Snapshot
		{
			std::uint64_t first{};
			std::uint64_t end{};
			TrackerFrame frame;
		};

		void publish(std::uint64_t first, std::uint64_t end);
		// Puts the module at a sample of its timeline exactly.
		void place(std::uint64_t first);
		std::shared_ptr<const TrackerPattern> formatted(int index);

		const std::filesystem::path path_;
		std::mutex renderMutex_;
		std::unique_ptr<class TrackerDecoder> decoder_;
		bool loaded_{};
		bool ok_{};
		std::uint64_t nextSample_{};
		std::uint64_t cacheStart_{};
		std::vector<float> pcm_;
		TrackerMix appliedMix_;
		std::shared_ptr<const TrackerPattern> pattern_;
		std::shared_ptr<const TrackerPattern> previousPattern_;
		int previousRow_{};
		std::shared_ptr<const TrackerPattern> nextPattern_;
		int lastOrder_{-1};
		std::map<int, std::shared_ptr<const TrackerPattern>> formatted_;

		mutable std::mutex dataMutex_;
		std::shared_ptr<const TrackerDetails> details_;
		std::deque<Snapshot> frames_;
		TrackerMix mix_;
		std::uint64_t revision_{};
	};
}
