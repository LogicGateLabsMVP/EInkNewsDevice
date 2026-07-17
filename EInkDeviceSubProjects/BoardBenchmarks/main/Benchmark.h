#pragma once
#include <Arduino.h>
#include <string.h>
#include <math.h>

// ---------------- Common base ----------------
#ifndef BENCH_RESULT_BUFSZ
  #define BENCH_RESULT_BUFSZ 64
#endif

struct FBenchOutcome {
  uint32_t microsElapsed = 0;
  uint32_t operations    = 0;
};

class FBenchmark {
public:
  virtual ~FBenchmark() {}

  uint32_t RunBenchmark() {
    uint32_t s = micros();
    FBenchOutcome oc = RunBenchmark_Derived();
    uint32_t e = micros();
    last_.microsElapsed = (e - s);
    return last_.microsElapsed;
  }

  virtual String GetBenchmarkName() const = 0;
  virtual FBenchOutcome RunBenchmark_Derived() = 0;

  String GetResultString() const { return String(last_.microsElapsed / 1000.0f); }
  uint32_t GetLastMicros() const { return last_.microsElapsed; }

protected:

private:
  FBenchOutcome last_{};
};


// ---------------- Int math ----------------
#ifndef INTMATH_ITERS
  #define INTMATH_ITERS 512UL
#endif

class Benchmark_IntMath : public FBenchmark {
public:
  String GetBenchmarkName() const override { return "Int Math"; }
  FBenchOutcome RunBenchmark_Derived() override {
    volatile int32_t a = 12345, b = 6789, c = 42;
    uint32_t ops = 0;
    for (uint32_t i = 0; i < INTMATH_ITERS; ++i) {
      a += b; ops++;
      b -= c; ops++;
      c = a * 3; ops++;
      a = b / 7; ops++;
      b = c % 5; ops++;

      a &= b; ops++;
      b |= c; ops++;
      c = a ^ 0xFF; ops++;

      a <<= 3; ops++;
      b >>= 2; ops++;

      ++c; ops++;
      --a; ops++;

      b = (a + c) ^ (b >> 1); ops += 2;
      a = (b > c ? b - c : c - b); ops++;
      b = (a < c ? a : c); ops++;
      c = (b > a ? b : a); ops++;
    }
    sink_ = a + b + c;
    FBenchOutcome r; r.operations = ops; return r;
  }
private: volatile uint32_t sink_{0};
};


// ---------------- Float math (only compiled if enabled externally) ----------------
#ifndef FLOATMATH_ITERS
  #define FLOATMATH_ITERS 512UL
#endif

class Benchmark_FloatMath : public FBenchmark {
public:
  String GetBenchmarkName() const override { return "Float Math"; }
  FBenchOutcome RunBenchmark_Derived() override {
    volatile float x = 1.1f, y = 2.3f, z = 3.7f;
    uint32_t ops = 0;
    for (uint32_t i = 0; i < FLOATMATH_ITERS; ++i) {
      x = x * 1.0001f + y; ops += 2;
      y = y * 0.9997f - z; ops += 2;
      z = sinf(x) + cosf(y); ops += 2;   // keep one pair of transcendentals to exercise libm
    }
    sink_ = x + y + z;
    FBenchOutcome r; r.operations = ops; return r;
  }
private: volatile float sink_{0};
};


// ---------------- CRC32 ----------------
#ifndef CRC_BYTES
  #define CRC_BYTES 256
#endif

static inline uint32_t bench_crc32_step(uint32_t crc, uint8_t data) {
  crc ^= data;
  for (uint8_t i = 0; i < 8; ++i) crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320UL : (crc >> 1);
  return crc;
}

class Benchmark_CRC32 : public FBenchmark {
public:
  String GetBenchmarkName() const override { return "CRC32"; }
  FBenchOutcome RunBenchmark_Derived() override {
    uint8_t buf[CRC_BYTES];
    for (uint32_t i = 0; i < CRC_BYTES; ++i) buf[i] = (uint8_t)(i * 131u + 7u);
    uint32_t crc = 0xFFFFFFFFUL;
    for (uint32_t i = 0; i < CRC_BYTES; ++i) crc = bench_crc32_step(crc, buf[i]);
    sink_ = ~crc;
    FBenchOutcome r; r.operations = CRC_BYTES; return r;
  }
private: volatile uint32_t sink_{0};
};


// ---------------- GPIO toggle ----------------
#ifndef GPIO_TOGGLE_COUNT
  #define GPIO_TOGGLE_COUNT 512UL
#endif

#ifndef BENCH_GPIO_PIN
  #define BENCH_GPIO_PIN 2
#endif

class Benchmark_GPIO_Toggle : public FBenchmark {
public:
  String GetBenchmarkName() const override { return "GPIO toggle"; }
  FBenchOutcome RunBenchmark_Derived() override {
    pinMode(BENCH_GPIO_PIN, OUTPUT);
    digitalWrite(BENCH_GPIO_PIN, LOW);
    for (uint32_t i = 0; i < GPIO_TOGGLE_COUNT; ++i) {
      digitalWrite(BENCH_GPIO_PIN, HIGH);
      digitalWrite(BENCH_GPIO_PIN, LOW);
    }
    FBenchOutcome r; r.operations = GPIO_TOGGLE_COUNT * 2; sink_ = r.operations; return r;
  }
private: volatile uint32_t sink_{0};
};


// ---------------- Matrix 4x4 multiply ----------------
#ifndef MATMUL_REPEAT
  #define MATMUL_REPEAT 256
#endif

class Benchmark_MatrixMul4x4 : public FBenchmark {
public:
  String GetBenchmarkName() const override { return "Matrix Math"; }
  FBenchOutcome RunBenchmark_Derived() override {
    float A[16], B[16], C[16];
    for (int i = 0; i < 16; ++i) { A[i] = (i % 5 ? 0.1f * i : 1.f); B[i] = (i % 7 ? 0.05f * i : 1.f); }
    uint32_t ops = 0;
    for (uint32_t r = 0; r < MATMUL_REPEAT; ++r) {
      matmul4(C, A, B); ops += 16 * 8; // ~128 mul/adds
      for (int i = 0; i < 16; ++i) { A[i] = B[i]; B[i] = C[i]; }
    }
    sink_ = C[0] + C[5] + C[10] + C[15];
    FBenchOutcome o; o.operations = ops; return o;
  }
private:
  static inline void matmul4(float* C, const float* A, const float* B) {
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        float s = 0;
        s += A[r*4+0]*B[0*4+c];
        s += A[r*4+1]*B[1*4+c];
        s += A[r*4+2]*B[2*4+c];
        s += A[r*4+3]*B[3*4+c];
        C[r*4+c] = s;
      }
    }
  }
  volatile float sink_{0};
};


// ---------------- Memory ops ----------------
#ifndef MEMCOPY_BYTES
  #define MEMCOPY_BYTES 512
#endif

class Benchmark_MemCopy : public FBenchmark {
public:
  String GetBenchmarkName() const override { return "Memory Ops"; }
  FBenchOutcome RunBenchmark_Derived() override {
    uint32_t ops = 0;
    // memset/memcpy on small buffers
    {
      uint8_t a[MEMCOPY_BYTES], b[MEMCOPY_BYTES];
      memset(a, 0xAA, sizeof(a)); ops++;
      memset(b, 0x00, sizeof(b)); ops++;
      memcpy(b, a, sizeof(a));    ops++;
      for (size_t i = 0; i < sizeof(a); ++i) { if (b[i] != 0xAA) break; }
    }
    // new/delete small objects
    for (int i = 0; i < 128; ++i) { uint8_t* p = new uint8_t; *p = (uint8_t)i; delete p; ops += 2; }
    for (int i = 0; i < 64;  ++i) { uint8_t* q = new uint8_t[16]; q[0]=(uint8_t)i; delete[] q; ops += 2; }
    // malloc/free
    for (int i = 0; i < 128; ++i) { void* p = malloc(1); free(p); ops += 2; }
    for (int i = 0; i < 64;  ++i) { void* q = malloc(16); free(q); ops += 2; }
    FBenchOutcome o; o.operations = ops; return o;
  }
};


// ---------------- Sort (multi-item) ----------------
#ifndef SORT_COUNT
  #define SORT_COUNT 64   // keep tiny for AVR
#endif

class Benchmark_Sort : public FBenchmark {
public:
  String GetBenchmarkName() const override { return "Sort"; }

  FBenchOutcome RunBenchmark_Derived() override {
    int base[SORT_COUNT];
    for (int i = 0; i < SORT_COUNT; ++i) base[i] = (i * 1103515245u + 12345u) & 0x7FFFFFFF;

    uint32_t totalMicros = 0, totalOps = 0;
    for (size_t a = 0; a < ALG_COUNT; ++a) {
      int data[SORT_COUNT];
      for (int i = 0; i < SORT_COUNT; ++i) data[i] = base[i];

      uint32_t ops = 0;
      uint32_t t0 = micros();
      switch (a) {
        case ALG_INSERTION: sort_insertion(data, SORT_COUNT, ops); break;
        case ALG_SELECTION: sort_selection(data, SORT_COUNT, ops); break;
        case ALG_QUICK:     sort_quick(data, 0, SORT_COUNT-1, ops); break;
      }
      uint32_t dt = micros() - t0;
      totalMicros += dt; totalOps += ops;

      long checksum = 0;
      for (int i = 0; i < SORT_COUNT; ++i) checksum += (long)data[i] * (i+1);
      sink_ ^= checksum;

      formatItem(itemResult_[a], sizeof(itemResult_[a]), dt, ops);
    }
    FBenchOutcome o; o.microsElapsed = totalMicros; o.operations = totalOps; return o;
  }

private:
  volatile long sink_{0};
  enum AlgoId { ALG_INSERTION=0, ALG_SELECTION, ALG_QUICK, ALG_COUNT };
  char itemResult_[ALG_COUNT][BENCH_RESULT_BUFSZ];

  static void formatItem(char* out, size_t n, uint32_t microsElapsed, uint32_t /*ops*/) {
    float ms = microsElapsed / 1000.0f;
    snprintf(out, n, "%.2f ms", ms);
  }
  static inline void swap_i(int& a, int& b, uint32_t& ops) { int t=a; a=b; b=t; ops++; }
  static void sort_insertion(int* a, int n, uint32_t& ops) {
    for (int i = 1; i < n; ++i) {
      int key = a[i]; ops++;
      int j = i - 1;
      while (j >= 0 && (ops++, a[j] > key)) { a[j+1] = a[j]; ops++; --j; }
      a[j+1] = key; ops++;
    }
  }
  static void sort_selection(int* a, int n, uint32_t& ops) {
    for (int i=0;i<n-1;++i) {
      int minIdx=i;
      for (int j=i+1;j<n;++j) { if ((ops++, a[j] < a[minIdx])) minIdx=j; }
      if (minIdx!=i) swap_i(a[i], a[minIdx], ops);
    }
  }
  static void sort_quick(int* a, int lo, int hi, uint32_t& ops) {
    if (lo >= hi) return;
    int i=lo, j=hi; int pivot=a[(lo+hi)/2]; ops++;
    while (i<=j) {
      while ((ops++, a[i]<pivot)) ++i;
      while ((ops++, a[j]>pivot)) --j;
      if (i<=j) { swap_i(a[i], a[j], ops); ++i; --j; }
    }
    if (lo<j)  sort_quick(a, lo, j, ops);
    if (i<hi)  sort_quick(a, i, hi, ops);
  }
};

