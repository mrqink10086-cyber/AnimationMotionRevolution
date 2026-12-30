#pragma once

#include <cmath>
#include <cstdint>
#include <map>
#include <mutex>

namespace amr
{
	template <class Point>
	bool FinitePoint(const Point& p) noexcept
	{
		return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
	}

	template <class Point>
	bool SafeMotionPoint(const Point& p) noexcept
	{
		// Leave room for the squared length of a difference of two 3D points
		// in single precision (12 * 2^124 < FLT_MAX).
		constexpr float limit = 0x1p62F;
		return std::abs(p.x) <= limit && std::abs(p.y) <= limit && std::abs(p.z) <= limit;
	}

	// A sequential time rewind is a valid loop. A conflicting computation
	// must not replay an older sample over a newer commit.
	struct MotionOrder
	{
		std::uint64_t committed{};

		bool Stale(std::uint64_t request, std::uint64_t observed, float time, float latest) const noexcept
		{
			return request <= committed || (observed != committed && time < latest);
		}
	};

	// One writer per actor. A concurrent or reentrant request asks that writer
	// to resample after the engine call. Never hold the lock across callbacks.
	class GraphUpdates
	{
	public:
		template <class Publish>
		void Refresh(std::uint32_t actor, Publish publish)
		{
			std::unique_lock lock(mutex);
			auto [entry, inserted] = pending.try_emplace(actor, false);
			if (!inserted) {
				entry->second = true;
				return;
			}
			do {
				entry->second = false;
				lock.unlock();
				try {
					publish();
				} catch (...) {
					lock.lock();
					pending.erase(entry);
					throw;
				}
				lock.lock();
			} while (entry->second);
			pending.erase(entry);
		}

	private:
		std::mutex mutex;
		std::map<std::uint32_t, bool> pending;
	};
}
