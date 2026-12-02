/*
 * VNG pixel arithmetic derived from LibRaw 0.22.2 misc_demosaic.cpp.
 * Copyright 2019-2025 LibRaw LLC (info@libraw.org).
 * Available under LGPL-2.1 or CDDL-1.0, as with the original LibRaw source.
 */
#if defined(LIBRAW_USE_OPENMP)
  const unsigned vngWorkers = static_cast<unsigned>(std::max(1, omp_get_max_threads()));
#elif defined(__APPLE__) && !defined(RAWLAB_VNG_FORCE_STD_THREAD)
  const unsigned vngWorkers = std::min<unsigned>(std::max(1u, std::thread::hardware_concurrency()), 8u);
#else
  const unsigned vngWorkers = std::min<unsigned>(std::max(1u, std::thread::hardware_concurrency()), 8u);
#endif
  if (filters > 1000 && vngWorkers > 1)
  {
    using VngPixel = ushort[4];
    const int batchRows = 256;
    const size_t rowBytes = size_t(width) * sizeof(VngPixel);
    const auto release = [this](void *pointer) { free(pointer); };
    std::unique_ptr<ushort, decltype(release)> snapshot(
        static_cast<ushort *>(malloc((batchRows + 4) * rowBytes)), release);
    if (snapshot)
    {
      std::unique_ptr<int, decltype(release)> codeOwner(code[0][0], release);
      auto source = reinterpret_cast<VngPixel *>(snapshot.get());
      memcpy(source, image, 4 * rowBytes);
      const auto processRow = [&](int r, int batchFirst) {
        for (int col = 2; col < width - 2; ++col)
        {
          const ushort *pix = source[size_t(r - batchFirst + 2) * width + col];
          ushort *out = image[size_t(r) * width + col];
          const int *ip = code[r % prow][col % pcol];
          int gval[8] = {}, sum[4] = {}, g;
          while ((g = ip[0]) != INT_MAX)
          {
            const int diff = ABS(pix[g] - pix[ip[1]]) << ip[2];
            gval[ip[3]] += diff;
            ip += 5;
            if ((g = ip[-1]) == -1)
              continue;
            gval[g] += diff;
            while ((g = *ip++) != -1)
              gval[g] += diff;
          }
          ++ip;
          int gmin = gval[0], gmax = gval[0];
          for (g = 1; g < 8; ++g)
          {
            if (gmin > gval[g]) gmin = gval[g];
            if (gmax < gval[g]) gmax = gval[g];
          }
          if (gmax == 0)
          {
            memcpy(out, pix, sizeof(VngPixel));
            continue;
          }
          const int thold = gmin + (gmax >> 1);
          const int color = fcol(r, col);
          int num = 0;
          for (g = 0; g < 8; ++g, ip += 2)
          {
            if (gval[g] <= thold)
            {
              for (int c = 0; c < colors; ++c)
                if (c == color && ip[1])
                  sum[c] += (pix[c] + pix[ip[1]]) >> 1;
                else
                  sum[c] += pix[ip[0] + c];
              ++num;
            }
          }
          for (int c = 0; c < colors; ++c)
          {
            int value = pix[color];
            if (c != color) value += (sum[c] - sum[color]) / num;
            out[c] = CLIP(value);
          }
        }
      };
#if !defined(LIBRAW_USE_OPENMP) && !(defined(__APPLE__) && !defined(RAWLAB_VNG_FORCE_STD_THREAD))
      const unsigned maxBatchRows = height > 4 ? static_cast<unsigned>(MIN(batchRows, height - 4)) : 0u;
      const unsigned poolWorkers = maxBatchRows > 1u ? std::min<unsigned>(vngWorkers, maxBatchRows) : 1u;
      struct VngScopedPool {
        const decltype(processRow) &fn;
        std::mutex mutex;
        std::condition_variable workCv;
        std::condition_variable doneCv;
        std::vector<std::thread> threads;
        std::atomic<int> nextOffset{0};
        int currentFirst = 0;
        int currentCount = 0;
        uint64_t generation = 0;
        size_t activeWorkers = 0;
        bool stop = false;

        VngScopedPool(const decltype(processRow) &rowFn, unsigned workers) : fn(rowFn) {
          if (workers <= 1u) return;
          threads.reserve(workers - 1u);
          try {
            for (unsigned t = 1u; t < workers; ++t) {
#if defined(RAWLAB_VNG_THREAD_SPAWN_COUNTER)
              RAWLAB_VNG_THREAD_SPAWN_COUNTER();
#endif
              threads.emplace_back([this]() {
                uint64_t seen = 0;
                for (;;) {
                  int batchFirst = 0;
                  int batchCount = 0;
                  {
                    std::unique_lock<std::mutex> lock(mutex);
                    workCv.wait(lock, [this, seen]() { return stop || generation != seen; });
                    if (stop) break;
                    seen = generation;
                    batchFirst = currentFirst;
                    batchCount = currentCount;
                  }
                  for (;;) {
                    const int offset = nextOffset.fetch_add(1, std::memory_order_relaxed);
                    if (offset >= batchCount) break;
                    fn(batchFirst + offset, batchFirst);
                  }
                  {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (--activeWorkers == 0) doneCv.notify_one();
                  }
                }
              });
            }
          } catch (...) {
            shutdown();
            throw;
          }
        }

        void shutdown() noexcept {
          {
            std::lock_guard<std::mutex> lock(mutex);
            stop = true;
          }
          workCv.notify_all();
          for (auto &th : threads) {
            if (th.joinable()) th.join();
          }
          threads.clear();
        }

        ~VngScopedPool() { shutdown(); }

        void run(int batchFirst, int batchCount) {
          if (batchCount <= 1 || threads.empty()) {
            for (int r = batchFirst; r < batchFirst + batchCount; ++r) fn(r, batchFirst);
            return;
          }
          {
            std::lock_guard<std::mutex> lock(mutex);
            currentFirst = batchFirst;
            currentCount = batchCount;
            nextOffset.store(0, std::memory_order_relaxed);
            activeWorkers = threads.size();
            ++generation;
          }
          workCv.notify_all();
          for (;;) {
            const int offset = nextOffset.fetch_add(1, std::memory_order_relaxed);
            if (offset >= batchCount) break;
            fn(batchFirst + offset, batchFirst);
          }
          {
            std::unique_lock<std::mutex> lock(mutex);
            doneCv.wait(lock, [this]() { return activeWorkers == 0; });
          }
        }
      } vngPool(processRow, poolWorkers);
#endif
      for (int first = 2; first < height - 2; first += batchRows)
      {
        const int count = MIN(batchRows, height - 2 - first);
        // 回调只在调用线程运行；取消异常不跨越并行区域。
        RUN_CALLBACK(LIBRAW_PROGRESS_INTERPOLATE, (first - 2) / 256 + 1,
                     ((height - 3) / 256) + 1);
        memcpy(source + size_t(4) * width, image + size_t(first + 2) * width,
               size_t(count) * rowBytes);
#if defined(LIBRAW_USE_OPENMP)
#pragma omp parallel for schedule(static)
        for (int r = first; r < first + count; ++r)
        {
          processRow(r, first);
        }
#elif defined(__APPLE__) && !defined(RAWLAB_VNG_FORCE_STD_THREAD)
        if (count <= 1)
        {
          for (int r = first; r < first + count; ++r) processRow(r, first);
        }
        else
        {
          struct VngDispatchContext {
            const decltype(processRow) *fn;
            int firstRow;
          } ctx{&processRow, first};
          dispatch_apply_f(
              static_cast<size_t>(count),
              dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
              &ctx,
              [](void *rawCtx, size_t idx) {
                const auto *c = static_cast<const VngDispatchContext *>(rawCtx);
                (*c->fn)(c->firstRow + static_cast<int>(idx), c->firstRow);
              });
        }
#else
        vngPool.run(first, count);
#endif
        // 这四行仍是原始双线性结果；下一批不能从已写回的 image 重读。
        memmove(source, source + size_t(count) * width, 4 * rowBytes);
      }
      return;
    }
  }
