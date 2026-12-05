// api-test.cpp - tests of the library interface (src/bcmex.h).
//
//   api-test [--print]
//
// Round trips through every model and filter setting, the pinned checksums of
// the raw blocks (the same bytes on every platform), several threads at once,
// the limits on cap and out_cap, and damaged blocks, which must be refused or
// decode within out_cap, never crash. --print shows the checksums to pin.

#include "../src/bcmex.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <thread>
#include <vector>

// The out-of-memory test limits the address space of a child process, which
// sanitizers (they reserve terabytes of shadow memory) do not survive.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define API_TEST_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define API_TEST_SANITIZER 1
#endif
#endif
#if defined(__linux__) && !defined(API_TEST_SANITIZER)
#define API_TEST_NOMEM 1
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static int g_checks=0;
static int g_fails=0;

static void Check(bool ok, const std::string& what)
{
    ++g_checks;
    if (!ok)
    {
        ++g_fails;
        printf("FAIL: %s\n", what.c_str());
    }
}

static uint32_t Crc32(const unsigned char* p, size_t n)
{
    uint32_t c=0xFFFFFFFFu;
    for (size_t i=0; i<n; ++i)
    {
        c^=p[i];
        for (int k=0; k<8; ++k)
            c=(c>>1)^(0xEDB88320u&(0u-(c&1u)));
    }
    return c^0xFFFFFFFFu;
}

struct Rng
{
    uint32_t s;
    explicit Rng(uint32_t seed): s(seed*2654435761u+1u) {}
    uint32_t Next() { s^=s<<13; s^=s>>17; s^=s<<5; return s; } // xorshift32
};

typedef std::vector<unsigned char> Bytes;

// The samples: the same bytes on every machine.
static Bytes Sample(const std::string& name)
{
    Bytes b;
    if (name=="empty")
        return b;
    if (name=="one")
    {
        b.push_back('x');
        return b;
    }
    if (name=="text")
    {
        const char* words[]={"the ", "quick ", "brown ", "fox ", "jumps ", "over ", "lazy ",
                             "dog ", "and ", "a ", "block ", "sorting ", "compressor\n"};
        Rng r(1);
        while (b.size()<300000)
        {
            const char* w=words[r.Next()%13];
            b.insert(b.end(), w, w+strlen(w));
        }
        return b;
    }
    if (name=="random")
    {
        Rng r(2);
        for (int i=0; i<200000; ++i)
            b.push_back((unsigned char)r.Next());
        return b;
    }
    if (name=="runs")
    {
        Rng r(3);
        while (b.size()<150000)
        {
            const unsigned char c=(unsigned char)(r.Next()%4);
            const size_t len=1+r.Next()%300;
            b.insert(b.end(), len, c);
        }
        return b;
    }
    // x86: call and jump instructions with near targets, as in machine code.
    Rng r(4);
    b.push_back('M');
    b.push_back('Z');
    while (b.size()<200000)
    {
        const uint32_t k=r.Next()%8;
        if (k<2)
        {
            b.push_back(k? 0xE8: 0xE9);
            const uint32_t t=uint32_t(b.size()+(r.Next()%4096))-2048u;
            for (int i=0; i<4; ++i)
                b.push_back((unsigned char)(t>>(8*i)));
        }
        else
            b.push_back((unsigned char)(0x40+r.Next()%32));
    }
    return b;
}

static Bytes Compress(const Bytes& in, int model, int x86)
{
    Bytes out(in.size()+in.size()/8+64);
    const size_t n=bcmex_compress(in.empty()? NULL: &in[0], in.size(), &out[0], out.size(), model, x86);
    out.resize(n);
    return out;
}

static bool RoundTrip(const Bytes& in, const Bytes& z)
{
    if (z.empty())
        return false;
    if (bcmex_decoded_size(&z[0], z.size())!=(long long)in.size())
        return false;
    Bytes out(in.size()+16, 0xAA);
    const long long n=bcmex_decompress(&z[0], z.size(), &out[0], in.size());
    if (n!=(long long)in.size())
        return false;
    for (size_t i=in.size(); i<out.size(); ++i)
        if (out[i]!=0xAA)
            return false; // wrote past out_cap
    return !in.size() || memcmp(&in[0], &out[0], in.size())==0;
}

// Pinned: CRC-32 of the raw block for each sample, models 0, 1, 2 (x86 = -1).
struct Pin
{
    const char* name;
    uint32_t crc[3];
};

static const Pin kPins[]=
{
    {"empty",  {0x795748e0u, 0x969523deu, 0x7da298ddu}},
    {"one",    {0x19f685d2u, 0xee9ce9aau, 0xffe183d3u}},
    {"text",   {0x1ce82836u, 0xd0661550u, 0xfc43b213u}},
    {"random", {0xd066d433u, 0xb7d090a8u, 0x813ac196u}},
    {"runs",   {0x7b383aadu, 0xd3fbdba2u, 0x71b078bdu}},
    {"x86",    {0xbee01d6cu, 0x69ba5891u, 0xb6c99b74u}},
};

int main(int argc, char** argv)
{
    const bool print=argc>1 && strcmp(argv[1], "--print")==0;
    const int npins=int(sizeof(kPins)/sizeof(kPins[0]));

    // Round trips and pinned blocks.
    for (int s=0; s<npins; ++s)
    {
        const std::string name=kPins[s].name;
        const Bytes in=Sample(name);
        for (int model=0; model<=2; ++model)
        {
            for (int x86=-1; x86<=1; ++x86)
            {
                const Bytes z=Compress(in, model, x86);
                const std::string what=name+" -m"+char('0'+model)+" x86="+std::to_string(x86);
                Check(RoundTrip(in, z), what+": round trip");
                if (x86==-1)
                {
                    const uint32_t c=z.empty()? 0: Crc32(&z[0], z.size());
                    if (print)
                        printf("%-7s -m%d: 0x%08xu (%u bytes)\n", name.c_str(), model, c,
                               unsigned(z.size()));
                    else
                        Check(c==kPins[s].crc[model], what+": raw block differs from the pinned one");
                }
                if (!z.empty())
                    Check(z[0]==model, what+": method byte");
            }
        }
    }
    if (print)
        return 0;

    // The x86 decision: on for the x86 sample, off for text.
    {
        const Bytes x=Compress(Sample("x86"), 0, -1);
        const Bytes t=Compress(Sample("text"), 0, -1);
        Check(!x.empty() && x[1]==1, "x86=-1 turns the filter on for machine code");
        Check(!t.empty() && t[1]==0, "x86=-1 leaves the filter off for text");
    }

    // cap: exactly the size works, one byte less gives 0.
    {
        const Bytes in=Sample("text");
        const Bytes z=Compress(in, 1, 0);
        Bytes out(z.size());
        Check(bcmex_compress(&in[0], in.size(), &out[0], z.size(), 1, 0)==z.size(),
              "cap equal to the size");
        Check(out==z, "cap equal to the size: same bytes");
        Check(bcmex_compress(&in[0], in.size(), &out[0], z.size()-1, 1, 0)==0,
              "cap one byte short gives 0");
        Check(bcmex_compress(&in[0], in.size(), &out[0], 1, 1, 0)==0, "cap of 1 gives 0");
        const Bytes r=Sample("random");
        Bytes small(r.size()/2);
        Check(bcmex_compress(&r[0], r.size(), &small[0], small.size(), 2, 0)==0,
              "random data into half its size gives 0");
    }

    // out_cap: exactly the size works, one byte less gives -1.
    {
        const Bytes in=Sample("runs");
        const Bytes z=Compress(in, 2, 0);
        Bytes out(in.size());
        Check(bcmex_decompress(&z[0], z.size(), &out[0], in.size())==(long long)in.size(),
              "out_cap equal to the size");
        Check(bcmex_decompress(&z[0], z.size(), &out[0], in.size()-1)==-1,
              "out_cap one byte short gives -1");
    }

    // Invalid arguments.
    {
        unsigned char buf[64];
        const unsigned char src[4]={1, 2, 3, 4};
        Check(bcmex_compress(src, 4, buf, sizeof(buf), 3, 0)==0, "model 3 is refused");
        Check(bcmex_compress(src, 4, buf, sizeof(buf), -1, 0)==0, "model -1 is refused");
        Check(bcmex_compress(src, 4, buf, sizeof(buf), 0, 2)==0, "x86=2 is refused");
        Check(bcmex_compress(src, 4, NULL, 64, 0, 0)==0, "no dst is refused");
        const unsigned char bad[8]={3, 0, 0, 0, 0, 0, 0, 0};
        Check(bcmex_decompress(bad, 8, buf, sizeof(buf))==-1, "method 3 is refused");
        const unsigned char badf[8]={0, 2, 0, 0, 0, 0, 0, 0};
        Check(bcmex_decompress(badf, 8, buf, sizeof(buf))==-1, "unknown flags are refused");
        Check(bcmex_decompress(bad, 1, buf, sizeof(buf))==-1, "a 1-byte block is refused");
        Check(bcmex_decoded_size(bad, 8)==-1, "decoded_size refuses method 3");
        Check(bcmex_memory(2, 1<<20)>(size_t(190)<<20), "memory counts the model");
    }

    // Damaged blocks: bits flipped, cut short, bytes forced. Each must be
    // refused or decode to at most out_cap bytes; ASan checks the rest.
    {
        Rng r(99);
        int refused=0, decoded=0;
        for (int model=0; model<=2; ++model)
        {
            const Bytes in=Sample(model==1? "runs": "text");
            const Bytes z=Compress(in, model, -1);
            const size_t cap=in.size();
            Bytes out(cap+16);
            const int rounds= model==2? 60: 200;
            for (int k=0; k<rounds; ++k)
            {
                Bytes d=z;
                switch (k%3)
                {
                case 0: d[r.Next()%d.size()]^=(unsigned char)(1u<<(r.Next()%8)); break;
                case 1: d.resize(1+r.Next()%(d.size()-1)); break;
                default: for (int i=2; i<10 && i<(int)d.size(); ++i) d[i]=(unsigned char)r.Next(); break;
                }
                memset(&out[cap], 0xAA, 16);
                const long long n=bcmex_decompress(&d[0], d.size(), &out[0], cap);
                bool guard=true;
                for (size_t i=cap; i<out.size(); ++i)
                    guard=guard && out[i]==0xAA;
                Check(guard && n>=-1 && n<=(long long)cap, "damaged block stays within out_cap");
                if (n<0) ++refused; else ++decoded;
            }
        }
        printf("damaged blocks: %d refused, %d decoded to some bytes\n", refused, decoded);
    }

    // Out of memory is BCMEX_NO_MEMORY, not -1: decode a model 2 block (190 MB
    // of tables) in a child limited to 64 MB more than it has mapped.
#ifdef API_TEST_NOMEM
    {
        const Bytes in=Sample("text");
        const Bytes z=Compress(in, 2, 0);
        Bytes out(in.size());
        fflush(stdout);
        const pid_t pid=fork();
        if (pid==0)
        {
            long long mapped=0;
            if (FILE* f=fopen("/proc/self/statm", "r"))
            {
                long pages=0;
                if (fscanf(f, "%ld", &pages)==1)
                    mapped=(long long)pages*sysconf(_SC_PAGESIZE);
                fclose(f);
            }
            struct rlimit rl;
            rl.rlim_cur=rl.rlim_max=rlim_t(mapped+(64LL<<20));
            if (mapped<=0 || setrlimit(RLIMIT_AS, &rl)!=0)
                _exit(2);
            const long long r=bcmex_decompress(&z[0], z.size(), &out[0], out.size());
            _exit(r==BCMEX_NO_MEMORY? 0: r==-1? 3: 4);
        }
        int st=0;
        Check(pid>0 && waitpid(pid, &st, 0)==pid && WIFEXITED(st) && WEXITSTATUS(st)==0,
              "out of memory gives BCMEX_NO_MEMORY (child exit "+
              std::to_string(WIFEXITED(st)? WEXITSTATUS(st): -1)+")");
        Check(bcmex_decompress(&z[0], z.size(), &out[0], out.size())==(long long)in.size(),
              "the same block decodes with memory");
    }
#endif
    Check(BCMEX_NO_MEMORY==-2, "BCMEX_NO_MEMORY is -2");

    // Threads: eight calls at once give the same blocks as one at a time.
    {
        const char* names[]={"text", "random", "runs", "x86"};
        std::vector<Bytes> ins, want;
        for (int i=0; i<8; ++i)
        {
            ins.push_back(Sample(names[i%4]));
            want.push_back(Compress(ins.back(), i%3, -1));
        }
        std::vector<Bytes> got(8);
        std::vector<int> ok(8, 0);
        std::vector<std::thread> th;
        for (int i=0; i<8; ++i)
            th.push_back(std::thread([&, i]() {
                got[i]=Compress(ins[i], i%3, -1);
                ok[i]=RoundTrip(ins[i], got[i]);
            }));
        for (size_t i=0; i<th.size(); ++i)
            th[i].join();
        for (int i=0; i<8; ++i)
        {
            Check(got[i]==want[i], std::string("thread ")+char('0'+i)+": same block");
            Check(ok[i]!=0, std::string("thread ")+char('0'+i)+": round trip");
        }
    }

    if (g_fails)
    {
        printf("%d of %d API checks FAILED\n", g_fails, g_checks);
        return 1;
    }
    printf("all %d API checks passed\n", g_checks);
    return 0;
}
