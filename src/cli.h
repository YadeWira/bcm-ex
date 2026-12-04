/*

BCM - A BWT-based file compressor

Copyright (C) 2008-2021 Ilya Muravyov

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.

*/

/*

The command line of bcm-ex 2.2, following the c-ex family contract.

This file is new in bcm-ex, Copyright (C) 2026 Yade Wira Bravo, and is
distributed under the same Apache License, Version 2.0, as the rest of the
work. It is included at the end of bcm.cpp and uses its codec.

  bcm a FILE...      compress (the classic `bcm FILE [OUT]` still works)
  bcm x FILE.bcm...  decompress (classic: bcm -d)
  bcm t FILE.bcm...  test (classic: bcm -t)
  bcm info FILE...   describe any file
  bcm bench FILE...  measure compression and decompression here
  bcm selftest       built-in samples, every model

What every write does: a temporary file next to the output, fsync, then a
rename that never replaces an existing file unless -f, then fsync of the
directory. Compression decodes its own output and compares it with the input
before the rename (--no-verify skips that). An interrupted run leaves no file
under the final name, and the cancel handler deletes the temporary.

Exit status: 0 success, 1 a file could not be processed, 2 usage error,
3 internal error (a bug), 128 + the signal when killed.

*/

#ifndef BCM_CLI_H
#define BCM_CLI_H

#include "sys.h"

#include <new>

namespace cli
{

enum Command { CMD_NONE, CMD_A, CMD_X, CMD_T, CMD_INFO, CMD_BENCH, CMD_SELFTEST };

struct Options
{
    Command cmd;
    bool legacy;         // no command word: the classic bcm syntax
    int method;
    int bsize;
    bool bsize_set;
    bool force;
    int quiet;           // -q: no messages or warnings; -qq: no errors either
    bool to_stdout;
    std::string output;  // -o FILE
    std::string outdir;  // --output-dir DIR
    bool dry_run;
    S64 max_output;
    S64 max_memory;
    bool clean_temps;
    bool sync;
    int verify;          // -1 default, 0 --no-verify, 1 --verify
    bool multiple;
    int color;           // 0 auto, 1 always, 2 never
    int progress;        // 0 auto, 1 always, 2 never
    bool json;
    bool help;
    bool version;
    bool flag_d;
    bool flag_t;
    std::vector<std::string> files;

    Options(): cmd(CMD_NONE), legacy(false), method(1), bsize(1<<24), bsize_set(false),
               force(false), quiet(0), to_stdout(false), dry_run(false), max_output(-1),
               max_memory(-1), clean_temps(false), sync(true), verify(-1), multiple(false),
               color(0), progress(0), json(false), help(false), version(false),
               flag_d(false), flag_t(false) {}
};

static Options g_opt;

// ---------------------------------------------------------------------------
// Messages. Errors and warnings go to stderr as "bcm: FILE: message"; the
// one-line report of each file goes to stdout, or to stderr when the data
// itself is on stdout.

static bool g_color_out=false;
static bool g_color_err=false;
static bool g_utf8=false;
static FILE* g_msg=stdout;   // where reports go
static bool g_progress_on=false;
static bool g_progress_drawn=false;

static const char* const kRed="\x1b[31m";
static const char* const kYellow="\x1b[33m";
static const char* const kGreen="\x1b[32m";
static const char* const kBold="\x1b[1m";
static const char* const kDim="\x1b[2m";
static const char* const kReset="\x1b[0m";

static std::string Fmt(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const std::string s=Format(fmt, ap);
    va_end(ap);
    return s;
}

static void ClearProgress()
{
    if (g_progress_drawn)
    {
        const int w=sys::TermWidth(stderr);
        std::string s="\r";
        s.append(size_t(w>1? w-1: 79), ' ');
        s+="\r";
        sys::Write(stderr, s);
        fflush(stderr);
        g_progress_drawn=false;
    }
}

static std::string Paint(bool on, const char* code, const std::string& s)
{
    return on? std::string(code)+s+kReset: s;
}

static void Error(const std::string& file, const std::string& msg)
{
    if (g_opt.quiet>=2)
        return;
    ClearProgress();
    std::string s=Paint(g_color_err, kBold, "bcm:")+" ";
    if (!file.empty())
        s+=file+": ";
    s+=Paint(g_color_err, kRed, msg)+"\n";
    sys::Write(stderr, s);
    fflush(stderr);
}

static void Warn(const std::string& file, const std::string& msg)
{
    if (g_opt.quiet)
        return;
    ClearProgress();
    std::string s=Paint(g_color_err, kBold, "bcm:")+" ";
    if (!file.empty())
        s+=file+": ";
    s+=Paint(g_color_err, kYellow, msg)+"\n";
    sys::Write(stderr, s);
    fflush(stderr);
}

static void Report(const std::string& line)
{
    if (g_opt.quiet)
        return;
    ClearProgress();
    const bool c=(g_msg==stdout)? g_color_out: g_color_err;
    sys::Write(g_msg, Paint(c, kBold, "bcm:")+" "+line+"\n");
    fflush(g_msg);
}

static bool PaintReport()
{
    return (g_msg==stdout)? g_color_out: g_color_err;
}

static std::string Size(S64 n)
{
    char b[48];
    if (n<10000)
        snprintf(b, sizeof(b), "%lld B", (long long)n);
    else if (n<10000000)
        snprintf(b, sizeof(b), "%.1f KB", double(n)/1e3);
    else if (n<10000000000LL)
        snprintf(b, sizeof(b), "%.1f MB", double(n)/1e6);
    else
        snprintf(b, sizeof(b), "%.2f GB", double(n)/1e9);
    return b;
}

static double Now()
{
    return std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------------
// Progress, on stderr, only when it is a terminal and neither -q nor --json.
// It is redrawn at most every 100 ms and only after at least another 1% (or,
// when the total is unknown, every 100 ms with a spinner).

static std::string g_plabel;
static std::string g_pfile;
static double g_pstart=0;
static double g_plast=0;
static int g_ppct=-1;
static int g_pspin=0;

static void StartProgress(const char* label, const std::string& file)
{
    g_plabel=label;
    g_pfile=file;
    g_pstart=Now();
    g_plast=0;
    g_ppct=-1;
}

static std::string Bar(double frac, int width)
{
    std::string s;
    const int full=int(frac*width+0.5);
    for (int i=0; i<width; ++i)
    {
        if (g_utf8)
            s+= i<full? "\xe2\x96\x88": "\xe2\x96\x91"; // full block, light shade
        else
            s+= i<full? '#': '-';
    }
    return s;
}

static void DrawProgress(S64 done)
{
    const double t=Now();
    const S64 total=g_total;
    int pct=-1;
    if (total>0)
    {
        pct=int(double(done)*100.0/double(total));
        if (pct>100) pct=100;
        if (t-g_plast<0.1 || pct<=g_ppct)
            return;
    }
    else if (t-g_plast<0.1)
        return;
    g_plast=t;
    g_ppct=pct;

    const double el=t-g_pstart;
    const double speed=el>0? double(done)/el/1e6: 0;
    const int width=sys::TermWidth(stderr);
    std::string line=" "+g_plabel+" ";
    if (pct>=0)
    {
        line+=Bar(double(pct)/100.0, 20)+Fmt(" %3d%%  %.1f MB/s", pct, speed);
        if (pct>0 && el>1)
            line+=Fmt("  ETA %.0f s", el*(100-pct)/pct);
    }
    else
    {
        static const char* const ascii[]={"|", "/", "-", "\\"};
        static const char* const fancy[]={"\xe2\xa0\x8b", "\xe2\xa0\x99", "\xe2\xa0\xb9",
                                         "\xe2\xa0\xb8", "\xe2\xa0\xbc", "\xe2\xa0\xb4",
                                         "\xe2\xa0\xa6", "\xe2\xa0\xa7"};
        line+= g_utf8? fancy[g_pspin++%8]: ascii[g_pspin++%4];
        line+=Fmt(" %s  %.1f MB/s", Size(done).c_str(), speed);
    }
    line+="  "+g_pfile;
    // Fit the terminal: count characters, not bytes.
    std::string fit;
    int cols=0;
    for (size_t i=0; i<line.size(); ++i)
    {
        if ((U8(line[i])&0xC0)!=0x80)
        {
            if (cols>=width-1)
                break;
            ++cols;
        }
        fit+=line[i];
    }
    std::string s="\r"+Paint(g_color_err, kDim, fit);
    if (cols<width-1)
        s.append(size_t(width-1-cols), ' ');
    sys::Write(stderr, s);
    fflush(stderr);
    g_progress_drawn=true;
}

} // namespace cli

static void Progress(S64 done)
{
    if (cli::g_progress_on)
        cli::DrawProgress(done);
}

static void CheckCancel()
{
    // The cancel handler deletes the temporary and lets the signal end the
    // process; nothing to unwind here.
}

namespace cli
{

// ---------------------------------------------------------------------------
// Paths

static std::string DirOf(const std::string& p)
{
    const size_t s=p.find_last_of("/\\");
    if (s==std::string::npos)
        return ".";
    if (s==0)
        return p.substr(0, 1);
    return p.substr(0, s);
}

static std::string BaseOf(const std::string& p)
{
    const size_t s=p.find_last_of("/\\");
    return s==std::string::npos? p: p.substr(s+1);
}

static std::string Join(const std::string& dir, const std::string& name)
{
    if (dir.empty() || dir==".")
        return name;
    const char last=dir[dir.size()-1];
    return (last=='/' || last=='\\')? dir+name: dir+"/"+name;
}

static bool EndsWith(const std::string& s, const char* suf)
{
    const size_t n=strlen(suf);
    return s.size()>=n && s.compare(s.size()-n, n, suf)==0;
}

// ".NAME.PID.bcmtmp" next to the output. A long NAME is shortened (at a
// character boundary) so the temporary still fits the file system's limit.
static std::string TempFor(const std::string& out)
{
    std::string base=BaseOf(out);
    if (base.size()>200)
    {
        size_t cut=200;
        while (cut>0 && (U8(base[cut])&0xC0)==0x80)
            --cut;
        base.erase(cut);
    }
    return Join(DirOf(out), Fmt(".%s.%lu.bcmtmp", base.c_str(), sys::Pid()));
}

static void RemoveOldTemps(const std::string& dir)
{
    const time_t now=time(NULL);
    sys::ListDir(dir, [&](const std::string& name, time_t mtime)
    {
        if (name.size()<10 || name[0]!='.' || !EndsWith(name, ".bcmtmp"))
            return;
        const std::string stem=name.substr(0, name.size()-7);
        const size_t dot=stem.find_last_of('.');
        if (dot==std::string::npos || dot==stem.size()-1)
            return;
        const std::string pid=stem.substr(dot+1);
        if (pid.find_first_not_of("0123456789")!=std::string::npos)
            return;
        if (now-mtime<3600 || sys::PidAlive(strtoul(pid.c_str(), NULL, 10)))
            return;
        const std::string p=Join(dir, name);
        if (sys::Remove(p)==0)
            Report(Fmt("removed the old temporary file %s", p.c_str()));
        else
            Warn(p, Fmt("cannot remove: %s", strerror(errno)));
    });
}

// ---------------------------------------------------------------------------
// The stream header

struct Header
{
    bool bcm2;
    int method;
    uint32_t filter;
    int bsize;       // BCM2: the block size the encoder used; BCM!: 0 (not stated)
    int max_block;
};

static const char* ModelName(int m)
{
    return m==2? "strong mixing (-m2)": m==1? "mixing (-m1)": "BCM's model (-m0)";
}

// Reads and checks the header. Returns false for a file that is not a bcm
// stream at all; throws for one that is, but is damaged or not supported.
static bool ReadHeader(FILE* f, Header* h)
{
    U8 b[4];
    const size_t got=fread(b, 1, 4, f);
    if (ferror(f))
        FailErrno("Read error");
    if (got<4)
        return false;
    const U32 id=LoadU32LE(b);
    h->bcm2=false;
    h->method=0;
    h->filter=0;
    h->bsize=0;
    h->max_block=BCM_MAX_BLOCK_MB<<20;
    if (id==BCM_ID)
        return true; // BCM 1.65 / bcm-ex 1.x: no filter, no further header
    if (id!=BCM2_ID)
        return false;
    h->bcm2=true;
    const int flags=getc(f);
    const int method=getc(f);
    U8 s[4];
    if (flags<0 || method<0 || fread(s, 1, 4, f)!=4)
        Fail("Corrupt header");
    const U32 blk=LoadU32LE(s);
    if (blk==0 || blk>U32(BCM_MAX_BLOCK_MB)<<20)
        Fail("Corrupt header: block size %u", blk);
    if (method>2)
        Fail("Unsupported method %d (this bcm reads 0, 1 and 2)", method);
    if (flags & ~(BCM2_FLAG_X86|BCM2_FLAG_LZP))
        Fail("Unsupported flags 0x%x", flags);
    if (flags & BCM2_FLAG_LZP)
        Fail("LZP streams are not supported");
    h->method=method;
    h->filter=uint32_t(flags);
    h->bsize=int(blk);
    h->max_block=int(blk);
    return true;
}

// Memory the decoder needs for a block size: the block, the suffix array (4
// bytes per byte), a second block buffer when two threads overlap blocks, and
// the model's tables.
static S64 DecodeMemory(int method, int bsize, int threads)
{
    const S64 model= method==2? S64(190)<<20: method==1? S64(72)<<20: S64(1)<<20;
    return S64(bsize)*5+(threads>1? S64(bsize): 0)+model;
}

template<class M>
static void RunDecompress(const Header& h)
{
    Decompress<M>(h.filter, h.max_block);
}

static void DecompressAny(const Header& h)
{
    if (h.method==2)
        RunDecompress<CM2>(h);
    else if (h.method==1)
        RunDecompress<CM1>(h);
    else
        RunDecompress<CM>(h);
}

static void CompressAny(int method, int bsize, uint32_t filter)
{
    if (method==2)
        Compress<CM2>(bsize, filter);
    else if (method==1)
        Compress<CM1>(bsize, filter);
    else
        Compress<CM>(bsize, filter);
}

// ---------------------------------------------------------------------------
// One file at a time. Every job leaves no temporary and no open file behind,
// whether it succeeds or throws.

struct Job
{
    FILE* fin;
    FILE* fout;
    FILE* fcmp;
    std::string tmp;
    bool direct;     // the output is a device or FIFO: written in place

    Job(): fin(NULL), fout(NULL), fcmp(NULL), direct(false) {}
    ~Job()
    {
        if (fin && fin!=stdin) fclose(fin);
        if (fout && fout!=stdout) fclose(fout);
        if (fcmp) fclose(fcmp);
        if (!tmp.empty())
        {
            sys::Remove(tmp);
            sys::SetTempToRemove("");
        }
        in=NULL;
        out=NULL;
        g_cmp=NULL;
        g_test=0;
        g_max_output=-1;
        g_max_memory=-1;
        g_total=-1;
    }
};

static FILE* OpenInput(const std::string& path)
{
    if (path=="-")
    {
        bcm_set_binary_stdin();
        return stdin;
    }
    if (sys::IsDir(path))
        Fail("is a directory");
    FILE* f=sys::OpenRead(path);
    if (!f)
        Fail("%s", strerror(errno));
    return f;
}

// Checks before anything is written. Returns whether an existing output may
// be replaced.
static bool CheckOutput(FILE* fin, const std::string& inpath, const std::string& outpath)
{
    if (outpath=="-")
        return false;
    if (sys::SameFile(fin, outpath))
        Fail("'%s' is the input file; choose another output", outpath.c_str());
    if (sys::IsDir(outpath))
        Fail("'%s' is a directory", outpath.c_str());
    if (sys::IsSpecialOutput(outpath))
        return false; // a device or FIFO: written in place, nothing is replaced
    if (!sys::Exists(outpath))
        return false;
    if (g_opt.force)
        return true;
    // Ask only a terminal, and only when standard input is not the data.
    if (inpath!="-" && bcm_stdin_is_tty() && !g_opt.dry_run)
    {
        ClearProgress();
        sys::Write(stderr, Fmt("bcm: '%s' already exists. Overwrite (y/n)? ", outpath.c_str()));
        fflush(stderr);
        const int c=getchar();
        int d=c;
        while (d!='\n' && d!=EOF)
            d=getchar();
        if (c=='y' || c=='Y')
            return true;
        Fail("not overwritten");
    }
    Fail("'%s' already exists; use -f to overwrite it", outpath.c_str());
}

static void OpenTemp(Job& j, const std::string& outpath)
{
    if (sys::IsSpecialOutput(outpath))
    {
        j.direct=true;
        j.fout=sys::OpenDirect(outpath);
        if (!j.fout)
            FailErrno(("cannot open '"+outpath+"'").c_str());
        return;
    }
    j.tmp=TempFor(outpath);
    sys::SetTempToRemove(j.tmp);
    j.fout=sys::CreateExclusive(j.tmp);
    if (!j.fout)
    {
        const int e=errno;
        j.tmp.clear();
        sys::SetTempToRemove("");
        Fail("cannot create a file in '%s': %s", DirOf(outpath).c_str(), strerror(e));
    }
}

// Flushes, syncs and closes the temporary.
static void CloseTemp(Job& j)
{
    if (fflush(j.fout) || ferror(j.fout))
        FailErrno("Write error");
    if (g_opt.sync && !j.direct && sys::SyncFile(j.fout))
        FailErrno("Write error (fsync)");
    FILE* f=j.fout;
    j.fout=NULL;
    out=NULL;
    if (fclose(f))
        FailErrno("Write error");
}

// The temporary becomes the output.
static void Commit(Job& j, const std::string& inpath, const std::string& outpath, bool replace)
{
    if (j.direct)
        return; // written in place
    if (sys::Rename(j.tmp, outpath, replace))
    {
        if (errno==EEXIST)
            Fail("'%s' already exists; use -f to overwrite it", outpath.c_str());
        FailErrno("cannot rename the temporary file");
    }
    j.tmp.clear();
    sys::SetTempToRemove("");
    if (g_opt.sync)
        sys::SyncDir(DirOf(outpath));
    if (inpath!="-")
        sys::CopyTimes(inpath, outpath);
}

static void WriteHeader(FILE* f, uint32_t filter, int method, int bsize)
{
    WriteU32LE(f, BCM2_ID);
    putc(int(filter&0xFF), f);
    putc(method, f);
    WriteU32LE(f, U32(bsize));
    if (ferror(f))
        FailErrno("Write error");
}

// Decodes the stream in `path` and compares it with `orig` (NULL: only the
// CRC, when the original was a pipe). A difference is a bug: exit 3.
static void VerifyFile(const std::string& path, const std::string& orig, const std::string& shown)
{
    Job j;
    j.fin=sys::OpenRead(path);
    if (!j.fin)
        FailErrno("cannot reopen the output to verify it");
    Header h;
    if (!ReadHeader(j.fin, &h))
        throw BcmError("the output is not a bcm stream", 3);
    if (!orig.empty() && orig!="-")
    {
        j.fcmp=sys::OpenRead(orig);
        if (!j.fcmp)
            FailErrno("cannot reopen the input to verify against it");
    }
    bcm_stat_t st;
    g_total= sys::Stat(path, &st)==0? S64(st.st_size): -1;
    StartProgress("verifying", shown);
    ResetCoder();
    in=j.fin;
    g_cmp=j.fcmp;
    g_test=1;
    DecompressAny(h);
}

static uint32_t ChooseFilter(FILE* f, int bsize)
{
    if (g_x86_mode==1)
        return BCM2_FLAG_X86;
    if (g_x86_mode==0 && LooksLikeX86(f, bsize))
        return BCM2_FLAG_X86;
    return 0;
}

static std::string Ratio(S64 a, S64 b)
{
    return a>0? Fmt("%.1f%%", double(b)*100.0/double(a)): std::string("-");
}

static void DoCompress(const std::string& inpath, const std::string& outpath)
{
    const double t0=Now();
    Job j;
    j.fin=OpenInput(inpath);
    const bool replace=CheckOutput(j.fin, inpath, outpath);
    const std::string shown= inpath=="-"? "(stdin)": inpath;

    if (g_opt.dry_run)
    {
        Report(Fmt("%s -> %s: would compress (%s, %d MB blocks)", shown.c_str(),
                   outpath=="-"? "(stdout)": outpath.c_str(), ModelName(g_opt.method),
                   g_opt.bsize>>20));
        return;
    }

    const uint32_t filter=ChooseFilter(j.fin, g_opt.bsize);
    bool verify= outpath=="-"? (g_opt.verify==1): (g_opt.verify!=0);

    // A regular input is compared byte by byte with the decoded stream; a pipe
    // or device given by name cannot be read twice, so only its CRC is checked.
    const bool regular= inpath!="-" && sys::IsRegularFile(j.fin);
    bcm_stat_t before;
    const bool have_before= regular && sys::FStat(j.fin, &before)==0;

    std::string target; // where the stream is written first
    if (outpath=="-" && !verify)
    {
        bcm_set_binary_stdout();
        j.fout=stdout;
    }
    else if (outpath=="-")
    {
        // --stdout --verify: staged in a temporary file, verified, then copied.
        target=Join(sys::TempDir(), Fmt(".bcm-stage.%lu.bcmtmp", sys::Pid()));
        j.tmp=target;
        sys::SetTempToRemove(target);
        j.fout=sys::CreateExclusive(target);
        if (!j.fout)
        {
            j.tmp.clear();
            sys::SetTempToRemove("");
            FailErrno("cannot create the staging file");
        }
    }
    else
    {
        OpenTemp(j, outpath);
        target=j.tmp;
        if (j.direct)
            verify=false; // a device cannot be read back
    }

    if (outpath=="-" && !verify && !g_opt.quiet)
        Warn(shown, "writing to standard output: not verified (--verify checks it first)");

    ResetCoder();
    in=j.fin;
    out=j.fout;
    WriteHeader(out, filter, g_opt.method, g_opt.bsize);
    StartProgress("compressing", shown);
    // The header's block size is what the encoder may use; Compress shrinks
    // it to the file size, and writes the same header value either way.
    CompressAny(g_opt.method, g_opt.bsize, filter);
    const S64 insize=g_in_size;
    S64 outsize=0;

    // An input that changed while it was read (a log being written) would
    // fail the comparison for a reason that is not a bug: say so instead.
    if (have_before)
    {
        bcm_stat_t after;
        if (sys::FStat(j.fin, &after)!=0 || after.st_size!=before.st_size ||
            after.st_mtime!=before.st_mtime || S64(after.st_size)!=insize)
            Fail("the file changed while it was being compressed; nothing was written");
    }

    if (j.fout==stdout)
    {
        fflush(stdout);
        if (ferror(stdout))
            FailErrno("Write error");
        outsize=-1;
    }
    else if (j.direct)
    {
        CloseTemp(j);
        outsize=-1;
    }
    else
    {
        CloseTemp(j);
        bcm_stat_t st;
        outsize= sys::Stat(target, &st)==0? S64(st.st_size): -1;
        if (verify)
            VerifyFile(target, regular? inpath: std::string(), shown);
        if (outpath=="-")
        {
            // Copy the verified stream to standard output.
            FILE* f=sys::OpenRead(target);
            if (!f)
                FailErrno("cannot reopen the staging file");
            bcm_set_binary_stdout();
            static U8 buf[1<<16];
            size_t n;
            bool bad=false;
            while ((n=fread(buf, 1, sizeof(buf), f))>0)
                if (fwrite(buf, 1, n, stdout)!=n) { bad=true; break; }
            fclose(f);
            if (bad || fflush(stdout))
                FailErrno("Write error");
        }
        else
            Commit(j, inpath, outpath, replace);
    }

    const double sec=Now()-t0;
    std::string line=Fmt("%s -> %s: %s -> %s", shown.c_str(),
                         outpath=="-"? "(stdout)": outpath.c_str(),
                         Size(insize).c_str(), outsize>=0? Size(outsize).c_str(): "?");
    if (outsize>=0)
        line+=" ("+Ratio(insize, outsize)+")";
    line+=Fmt(", %.1f s", sec);
    if (filter&BCM2_FLAG_X86)
        line+=", x86 filter";
    if (verify)
        line+=", "+Paint(PaintReport(), kGreen, regular? "verified": "verified (CRC-32)");
    Report(line);
}

static void DoDecompress(const std::string& inpath, const std::string& outpath, bool test)
{
    const double t0=Now();
    Job j;
    j.fin=OpenInput(inpath);
    const std::string shown= inpath=="-"? "(stdin)": inpath;
    Header h;
    if (!ReadHeader(j.fin, &h))
        Fail("not a bcm stream");

    bool replace=false;
    if (!test)
        replace=CheckOutput(j.fin, inpath, outpath);

    if (g_opt.dry_run)
    {
        Report(Fmt("%s -> %s: would %s (%s, %s)", shown.c_str(),
                   test? "(test)": outpath=="-"? "(stdout)": outpath.c_str(),
                   test? "test": "decompress", h.bcm2? "BCM2": "BCM! 1.x", ModelName(h.method)));
        return;
    }

    if (!test)
    {
        if (outpath=="-")
        {
            bcm_set_binary_stdout();
            j.fout=stdout;
        }
        else
            OpenTemp(j, outpath);
    }

    bcm_stat_t st;
    g_total= (inpath!="-" && sys::Stat(inpath, &st)==0)? S64(st.st_size): -1;
    StartProgress(test? "testing": "decompressing", shown);
    ResetCoder();
    in=j.fin;
    out=j.fout;
    g_test=test? 1: 0;
    g_max_output=g_opt.max_output;
    // --max-memory is checked by the decoder against the first block's real
    // size, for BCM2 and BCM! alike, before any block buffer is reserved.
    g_max_memory=g_opt.max_memory;
    g_model_memory=DecodeMemory(h.method, 0, 1);
    try
    {
        DecompressAny(h);
    }
    catch (BcmError&)
    {
        if (j.fout==stdout)
            Warn(shown, "part of the output was already written to standard output");
        throw;
    }
    const S64 outsize=g_out_size;

    if (!test)
    {
        if (j.fout==stdout)
        {
            if (fflush(stdout) || ferror(stdout))
                FailErrno("Write error");
        }
        else
        {
            CloseTemp(j);
            Commit(j, inpath, outpath, replace);
        }
    }

    const double sec=Now()-t0;
    if (test)
        Report(Fmt("%s: %s, CRC-32 %s, %s, %.1f s", shown.c_str(),
                   Paint(PaintReport(), kGreen, "ok").c_str(),
                   "matches", Size(outsize).c_str(), sec));
    else
        Report(Fmt("%s -> %s: %s, %.1f s, CRC-32 ok", shown.c_str(),
                   outpath=="-"? "(stdout)": outpath.c_str(), Size(outsize).c_str(), sec));
}

static std::string JsonStr(const std::string& s)
{
    std::string r="\"";
    for (size_t i=0; i<s.size(); ++i)
    {
        const U8 c=U8(s[i]);
        if (c=='"' || c=='\\') { r+='\\'; r+=char(c); }
        else if (c<0x20) r+=Fmt("\\u%04x", c);
        else r+=char(c);
    }
    return r+"\"";
}

static void DoInfo(const std::string& path)
{
    Job j;
    j.fin=OpenInput(path);
    const std::string shown= path=="-"? "(stdin)": path;
    S64 size=-1;
    bcm_stat_t st;
    if (path!="-" && sys::Stat(path, &st)==0)
        size=S64(st.st_size);
    Header h;
    bool ours=false;
    std::string why;
    try
    {
        ours=ReadHeader(j.fin, &h);
        if (!ours)
            why="not a bcm stream";
    }
    catch (BcmError& e)
    {
        if (e.code!=1)
            throw;
        why=e.msg;
    }
    if (ferror(j.fin))
        FailErrno("Read error");

    if (g_opt.json)
    {
        std::string s="{\"file\":"+JsonStr(shown);
        if (size>=0) s+=Fmt(",\"size\":%lld", (long long)size);
        if (!ours)
            s+=",\"bcm\":false,\"reason\":"+JsonStr(why)+"}";
        else if (!h.bcm2)
            s+=",\"bcm\":true,\"format\":\"BCM!\",\"writer\":\"BCM 1.x\",\"method\":0}";
        else
            s+=Fmt(",\"bcm\":true,\"format\":\"BCM2\",\"method\":%d,\"x86_filter\":%s,"
                   "\"block_size\":%d,\"decode_memory\":%lld,\"needs\":\"%s\"}",
                   h.method, (h.filter&BCM2_FLAG_X86)? "true": "false", h.bsize,
                   (long long)DecodeMemory(h.method, h.bsize, g_threads),
                   h.method? "bcm-ex 2.1": "bcm-ex 2.0");
        sys::Write(stdout, s+"\n");
        return;
    }

    if (!ours)
    {
        Report(Fmt("%s: refuses it: %s", shown.c_str(), why.c_str()));
        return;
    }
    std::string s=shown+":";
    if (!h.bcm2)
        s+=" BCM! stream (BCM 1.65 / bcm-ex 1.x), BCM's model; the block size is"
           " stated inside the stream";
    else
        s+=Fmt(" BCM2 stream, %s, %s, %d MB blocks (%d bytes), decoding needs about %s,"
               " readable by %s or newer",
               ModelName(h.method), (h.filter&BCM2_FLAG_X86)? "x86 filter": "no filter",
               h.bsize>>20, h.bsize, Size(DecodeMemory(h.method, h.bsize, g_threads)).c_str(),
               h.method? "bcm-ex 2.1": "bcm-ex 2.0");
    if (size>=0)
        s+=", "+Size(size);
    Report(s);
}

static void DoBench(const std::string& path)
{
    if (path=="-")
        Fail("bench needs a file, not standard input");
    Job j;
    j.fin=OpenInput(path);
    const std::string tmp=Join(sys::TempDir(), Fmt(".bcm-bench.%lu.bcmtmp", sys::Pid()));
    j.tmp=tmp;
    sys::SetTempToRemove(tmp);
    j.fout=sys::CreateExclusive(tmp);
    if (!j.fout)
    {
        j.tmp.clear();
        sys::SetTempToRemove("");
        FailErrno("cannot create a file in the temporary directory");
    }
    const uint32_t filter=ChooseFilter(j.fin, g_opt.bsize);

    const double t0=Now();
    ResetCoder();
    in=j.fin;
    out=j.fout;
    WriteHeader(out, filter, g_opt.method, g_opt.bsize);
    StartProgress("compressing", path);
    CompressAny(g_opt.method, g_opt.bsize, filter);
    const S64 insize=g_in_size;
    CloseTemp(j);
    const double tc=Now()-t0;
    bcm_stat_t st;
    const S64 outsize= sys::Stat(tmp, &st)==0? S64(st.st_size): -1;

    const double t1=Now();
    VerifyFile(tmp, path, path);
    const double td=Now()-t1;

    Report(Fmt("%s: %s -> %s (%s), %s, %d MB blocks, %d thread%s: compress %.1f s (%.1f MB/s),"
               " decompress %.1f s (%.1f MB/s)",
               path.c_str(), Size(insize).c_str(), Size(outsize).c_str(),
               Ratio(insize, outsize).c_str(), ModelName(g_opt.method), g_opt.bsize>>20,
               g_threads, g_threads==1? "": "s", tc, tc>0? double(insize)/tc/1e6: 0.0,
               td, td>0? double(insize)/td/1e6: 0.0));
}

// ---------------------------------------------------------------------------
// selftest: fixed samples through every model. The CRC-32 of each stream is
// pinned, so a build that writes different bytes is caught here, not by a
// user who cannot read a file elsewhere.

struct Sample
{
    const char* name;
    std::vector<U8> data;
};

static U32 g_lcg=12345;
static U32 Rand()
{
    g_lcg=g_lcg*1103515245u+12345u;
    return g_lcg>>8;
}

static std::vector<Sample> MakeSamples()
{
    std::vector<Sample> v;
    g_lcg=12345;
    Sample e; e.name="empty"; v.push_back(e);

    Sample t; t.name="text";
    static const char* const words[]={"the ", "of ", "compressor ", "block ", "and ",
        "stream ", "a ", "model ", "to ", "bytes ", "BWT ", "in ", "context ", "is ",
        "mixing ", "for ", "file ", "with ", "order ", "\n"};
    while (t.data.size()<300000)
    {
        const char* w=words[Rand()%20];
        t.data.insert(t.data.end(), w, w+strlen(w));
    }
    v.push_back(t);

    Sample b; b.name="records";
    for (U32 i=0; b.data.size()<200000; ++i)
    {
        const U32 r[4]={i, i*7+3, Rand()%1000, 0xC0FFEE};
        for (int k=0; k<4; ++k)
            for (int s=0; s<32; s+=8)
                b.data.push_back(U8(r[k]>>s));
    }
    v.push_back(b);

    Sample r; r.name="random";
    for (int i=0; i<65536; ++i)
        r.data.push_back(U8(Rand()));
    v.push_back(r);

    Sample x; x.name="x86";
    x.data.push_back('M'); x.data.push_back('Z');
    while (x.data.size()<131072)
    {
        const U32 k=Rand()%8;
        if (k<3)
        {
            const U32 rel=(Rand()%4096)-2048;
            x.data.push_back(0xE8);
            for (int s=0; s<32; s+=8)
                x.data.push_back(U8(rel>>s));
        }
        else
        {
            static const U8 ops[]={0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x5D, 0xC3, 0x90};
            x.data.push_back(ops[Rand()%9]);
        }
    }
    v.push_back(x);
    return v;
}

// CRC-32 of each compressed stream, per sample and model (0, 1, 2), with 1 MB
// blocks and the default x86 decision.
struct Pin { const char* name; U32 crc[3]; };
static const Pin kPins[]=
{
    {"empty",   {0x79565c8bu, 0xfef097c8u, 0xad6acc4cu}},
    {"text",    {0x09000dc2u, 0xb8ebee02u, 0x79a228d6u}},
    {"records", {0x5b939b0au, 0xe0469ab3u, 0xbe395766u}},
    {"random",  {0x46c0e162u, 0xe3b88484u, 0x7d63f199u}},
    {"x86",     {0xe2bd2464u, 0x12a908a8u, 0x444f6bd0u}},
};

static U32 FileCrc(const std::string& path)
{
    CRC c;
    FILE* f=sys::OpenRead(path);
    if (!f)
        FailErrno("cannot reopen");
    static U8 buf[1<<16];
    size_t n;
    while ((n=fread(buf, 1, sizeof(buf), f))>0)
        c.Update(buf, int(n));
    fclose(f);
    return c();
}

static int DoSelftest()
{
    const std::vector<Sample> samples=MakeSamples();
    const std::string dir=sys::TempDir();
    const bool print_pins=getenv("BCM_SELFTEST_PRINT")!=NULL;
    int failed=0;
    int bugs=0;
    const int saved_x86=g_x86_mode;
    g_x86_mode=0;
    for (size_t i=0; i<samples.size(); ++i)
    {
        const Sample& s=samples[i];
        const std::string src=Join(dir, Fmt(".bcm-self-%s.%lu.bcmtmp", s.name, sys::Pid()));
        const std::string dst=Join(dir, Fmt(".bcm-self-%s-z.%lu.bcmtmp", s.name, sys::Pid()));
        U32 got[3]={0, 0, 0};
        for (int m=0; m<3; ++m)
        {
            std::string what=Fmt("%-8s -m%d", s.name, m);
            try
            {
                {
                    Job w;
                    w.tmp=src;
                    w.fout=sys::CreateExclusive(src);
                    if (!w.fout)
                    {
                        w.tmp.clear();
                        FailErrno("cannot create a file in the temporary directory");
                    }
                    if (!s.data.empty() && fwrite(&s.data[0], 1, s.data.size(), w.fout)!=s.data.size())
                        FailErrno("Write error");
                    CloseTemp(w);
                    w.tmp.clear();
                }
                {
                    Job j;
                    j.tmp=src; // removed with the job
                    j.fin=sys::OpenRead(src);
                    if (!j.fin)
                        FailErrno("cannot reopen");
                    Job k;
                    k.tmp=dst;
                    k.fout=sys::CreateExclusive(dst);
                    if (!k.fout)
                    {
                        k.tmp.clear();
                        FailErrno("cannot create a file in the temporary directory");
                    }
                    const int bs=1<<20;
                    const uint32_t filter=ChooseFilter(j.fin, bs);
                    ResetCoder();
                    in=j.fin;
                    out=k.fout;
                    WriteHeader(out, filter, m, bs);
                    StartProgress("selftest", what);
                    CompressAny(m, bs, filter);
                    CloseTemp(k);
                    fclose(j.fin);
                    j.fin=NULL;
                    j.tmp.clear();
                    VerifyFile(dst, src, what);
                    got[m]=FileCrc(dst);
                    sys::Remove(src);
                    sys::Remove(dst);
                    k.tmp.clear();
                }
                const U32 want=kPins[i].crc[m];
                if (!print_pins && got[m]!=want)
                {
                    ++bugs;
                    Error("", Fmt("selftest %s: the stream differs from the pinned one"
                                  " (CRC-32 %08x, expected %08x)", what.c_str(), got[m], want));
                }
                else
                    Report(Fmt("selftest %s: %s", what.c_str(),
                               Paint(PaintReport(), kGreen, g_utf8? "\xe2\x9c\x93 ok": "[ok]").c_str()));
            }
            catch (BcmError& e)
            {
                sys::Remove(src);
                sys::Remove(dst);
                if (e.code==3) ++bugs; else ++failed;
                Error("", Fmt("selftest %s: %s", what.c_str(), e.msg.c_str()));
            }
        }
        if (print_pins)
            printf("    {\"%s\",%*s{0x%08xu, 0x%08xu, 0x%08xu}},\n", s.name,
                   int(8-strlen(s.name)), "", got[0], got[1], got[2]);
    }
    g_x86_mode=saved_x86;
    if (bugs)
    {
        Error("", "This is a bug in bcm-ex: please report it with the output of bcm -V"
                  " (see the FAQ in the wiki)");
        return 3;
    }
    if (!failed)
        Report(Fmt("selftest: all %d checks passed", int(samples.size())*3));
    return failed? 1: 0;
}

// ---------------------------------------------------------------------------
// Help and version

static void Usage(FILE* f)
{
    fprintf(f,
"bcm-ex " BCM_EX_VERSION " - a BWT file compressor (BCM by Ilya Muravyov)\n"
"Writes the BCM2 container and reads BCM 1.x streams.\n"
"\n"
"Usage: bcm [command] [options] FILE...\n"
"       bcm [options] infile [outfile]          (the classic syntax)\n"
"\n"
"Commands:\n"
"  a FILE...       compress FILE to FILE.bcm (the default without a command)\n"
"  x FILE.bcm...   decompress (classic: -d)\n"
"  t FILE.bcm...   test: decompress in memory, check the CRC-32 (classic: -t)\n"
"  info FILE...    describe a file: model, block size, memory to decode\n"
"  bench FILE...   measure compression and decompression on this machine\n"
"  selftest        built-in samples through every model\n"
"  A file named like a command is given as ./a or after --.\n"
"\n"
"Model and block (when compressing):\n"
"  -m1             mixing (default); -m2 stronger, ~2x slower, up to ~180 MB\n"
"                  more memory; -m0 BCM's original model, ~3x faster\n"
"  -b#             block size in MB, 1..2047 (default 16)\n"
"  -x, -x+, -x-    x86 filter: decide from the data (default), always, never\n"
"  -j#, --threads=N  threads for the BWT (default 4; 0: one per processor, at\n"
"                  most 8); the output is the same with any number of threads\n"
"\n"
"Output:\n"
"  -o FILE         output file (one input only)\n"
"  --output-dir=DIR  outputs in DIR\n"
"  -c, --stdout    write to standard output ('-' as infile reads stdin)\n"
"  -f, --force     replace an existing output (never the input itself)\n"
"  --multiple      every argument is an input (needed for more than two)\n"
"  --no-verify     do not decode the output before keeping it (a)\n"
"  --verify        verify also when writing to standard output (a)\n"
"  --no-sync       do not fsync (faster, less safe on power loss)\n"
"  --max-output=SIZE, --max-memory=SIZE  limits when decompressing\n"
"  --clean-temps   remove old temporary files left by killed runs\n"
"  -n, --dry-run   show what would be done, write nothing\n"
"\n"
"Messages:\n"
"  -q, -qq         quiet: no reports or warnings; -qq no errors either\n"
"  --color=auto|always|never, --progress=auto|always|never, --no-progress\n"
"  --json          info as one JSON object per line\n"
"  -h, --help      this help (bcm COMMAND --help for one command)\n"
"  -V, --version   version, build and system\n"
"\n"
"Exit status: 0 success, 1 a file could not be processed, 2 usage error,\n"
"3 internal error (a bug), 128 + the signal when killed.\n");
}

static void CommandUsage(Command c)
{
    const char* t=NULL;
    switch (c)
    {
    case CMD_A: t=
"Usage: bcm a [options] FILE [OUT]\n"
"       bcm a [options] --multiple FILE...\n"
"Compress each FILE to FILE.bcm (or OUT, -o FILE, --output-dir DIR).\n"
"The output is decoded and compared with the input before it is kept\n"
"(--no-verify skips that, roughly halving the time). Options: -m0/-m1/-m2,\n"
"-b#, -x/-x+/-x-, -j#, -f, -c/--stdout, -o, --output-dir, --no-sync, -n, -q.\n"; break;
    case CMD_X: t=
"Usage: bcm x [options] FILE.bcm [OUT]\n"
"       bcm x [options] --multiple FILE.bcm...\n"
"Decompress each FILE.bcm to FILE (or OUT, -o FILE, --output-dir DIR).\n"
"The CRC-32 is checked before the output gets its final name. A name\n"
"without .bcm needs OUT or -o. Options: -f, -c/--stdout, -o, --output-dir,\n"
"--max-output=SIZE, --max-memory=SIZE, -j#, --no-sync, -n, -q.\n"; break;
    case CMD_T: t=
"Usage: bcm t [options] FILE.bcm...\n"
"Decompress each file in memory and check its CRC-32; nothing is written.\n"
"Exit status 0 when every file is intact.\n"; break;
    case CMD_INFO: t=
"Usage: bcm info [--json] FILE...\n"
"Describe each file: format, model, filter, block size and the memory\n"
"needed to decode it. A file that is not a bcm stream is reported as such\n"
"with exit status 0; status 1 only when a file cannot be read.\n"; break;
    case CMD_BENCH: t=
"Usage: bcm bench [options] FILE...\n"
"Compress each file to a temporary file and decompress it, with the\n"
"current -m, -b, -x and -j, and report sizes and speeds.\n"; break;
    case CMD_SELFTEST: t=
"Usage: bcm selftest\n"
"Compress built-in samples with every model, decode them, and compare\n"
"each stream with the one this version must write.\n"; break;
    default: Usage(stdout); return;
    }
    fputs(t, stdout);
}

static void Version()
{
    printf("bcm-ex %s (writes BCM2, reads BCM 1.x, libsais %s)\n",
           BCM_EX_VERSION, LIBSAIS_VERSION_STRING);
    std::string comp;
#if defined(__clang__)
    comp=Fmt("clang %d.%d.%d", __clang_major__, __clang_minor__, __clang_patchlevel__);
#elif defined(__GNUC__)
    comp=Fmt("gcc %d.%d.%d", __GNUC__, __GNUC_MINOR__, __GNUC_PATCHLEVEL__);
#elif defined(_MSC_VER)
    comp=Fmt("MSVC %d", _MSC_VER);
#else
    comp="unknown compiler";
#endif
#if defined(__MINGW64__)
    comp+=" (mingw-w64)";
#elif defined(__MINGW32__)
    comp+=" (mingw)";
#endif
    const char* arch=
#if defined(__x86_64__) || defined(_M_X64)
        "x86_64";
#elif defined(__i386__) || defined(_M_IX86)
        "i386";
#elif defined(__aarch64__) || defined(_M_ARM64)
        "arm64";
#elif defined(__arm__)
        "arm";
#else
        "other";
#endif
    std::string omp="no threads (built without OpenMP)";
#if defined(_OPENMP)
    omp=Fmt("OpenMP %d, %d processors", _OPENMP, omp_get_num_procs());
#endif
    const char* simd=
#if defined(CM1_SSE2)
        ", SSE2";
#else
        "";
#endif
    printf("build:  %s, %s, %d-bit%s, %s\n", comp.c_str(), arch, int(sizeof(void*)*8), simd,
           omp.c_str());
    printf("system: %s\n", sys::SystemName().c_str());
}

// ---------------------------------------------------------------------------
// Arguments

static void UsageError(const std::string& msg)
{
    if (g_opt.quiet<2)
    {
        sys::Write(stderr, "bcm: "+msg+"\n");
        sys::Write(stderr, "Try 'bcm --help' for more information.\n");
    }
    exit(2);
}

static S64 ParseSize(const std::string& opt, const std::string& v)
{
    char* end=NULL;
    errno=0;
    const double d=strtod(v.c_str(), &end);
    if (end==v.c_str() || errno || !(d>=0) || d>1e18)
        UsageError("invalid size for "+opt+": '"+v+"'");
    double mul=1;
    std::string suf(end);
    if (suf=="K" || suf=="k" || suf=="KB" || suf=="KiB") mul=1024.0;
    else if (suf=="M" || suf=="MB" || suf=="MiB") mul=1048576.0;
    else if (suf=="G" || suf=="GB" || suf=="GiB") mul=1073741824.0;
    else if (!suf.empty() && suf!="B")
        UsageError("invalid size for "+opt+": '"+v+"' (use a number with K, M or G)");
    if (d*mul>9e18)
        UsageError("invalid size for "+opt+": '"+v+"' (too large)");
    return S64(d*mul);
}

static int ParseThreads(const std::string& v)
{
    char* end=NULL;
    errno=0;
    const long t=strtol(v.c_str(), &end, 10);
    if (v.empty() || *end || errno || t<0 || t>256)
        UsageError("Thread count is out of range (0..256)");
    return int(t);
}

static Command CommandOf(const std::string& s)
{
    if (s=="a") return CMD_A;
    if (s=="x") return CMD_X;
    if (s=="t") return CMD_T;
    if (s=="info") return CMD_INFO;
    if (s=="bench") return CMD_BENCH;
    if (s=="selftest") return CMD_SELFTEST;
    return CMD_NONE;
}

static void ParseArgs(const std::vector<std::string>& args)
{
    Options& o=g_opt;
    bool only_files=false;
    bool seen_positional=false;
    for (size_t ai=1; ai<args.size(); ++ai)
    {
        const std::string& a=args[ai];
        if (only_files || a=="-" || a.empty() || a[0]!='-')
        {
            if (!only_files && !seen_positional && o.cmd==CMD_NONE && CommandOf(a)!=CMD_NONE)
            {
                o.cmd=CommandOf(a);
                continue;
            }
            seen_positional=true;
            o.files.push_back(a);
            continue;
        }
        if (a=="--")
        {
            only_files=true;
            continue;
        }
        if (a[1]=='-')
        {
            std::string name=a.substr(2), val;
            bool has_val=false;
            const size_t eq=name.find('=');
            if (eq!=std::string::npos)
            {
                val=name.substr(eq+1);
                name=name.substr(0, eq);
                has_val=true;
            }
            auto need=[&]() -> std::string
            {
                if (has_val)
                    return val;
                if (ai+1>=args.size())
                    UsageError("option --"+name+" needs a value");
                return args[++ai];
            };
            auto none=[&]()
            {
                if (has_val)
                    UsageError("option --"+name+" takes no value");
            };
            if (name=="help") { none(); o.help=true; }
            else if (name=="version") { none(); o.version=true; }
            else if (name=="force") { none(); o.force=true; }
            else if (name=="quiet") { none(); ++o.quiet; }
            else if (name=="stdout") { none(); o.to_stdout=true; }
            else if (name=="dry-run") { none(); o.dry_run=true; }
            else if (name=="clean-temps") { none(); o.clean_temps=true; }
            else if (name=="no-sync") { none(); o.sync=false; }
            else if (name=="no-verify") { none(); o.verify=0; }
            else if (name=="verify") { none(); o.verify=1; }
            else if (name=="multiple") { none(); o.multiple=true; }
            else if (name=="json") { none(); o.json=true; }
            else if (name=="no-progress") { none(); o.progress=2; }
            else if (name=="threads") g_threads=ParseThreads(need());
            else if (name=="output-dir") o.outdir=need();
            else if (name=="output") o.output=need();
            else if (name=="max-output") o.max_output=ParseSize("--max-output", need());
            else if (name=="max-memory") o.max_memory=ParseSize("--max-memory", need());
            else if (name=="color" || name=="colour" || name=="progress")
            {
                const std::string v=need();
                const int w= v=="auto"? 0: v=="always"? 1: v=="never"? 2: -1;
                if (w<0)
                    UsageError("--"+name+" takes auto, always or never");
                (name=="progress"? o.progress: o.color)=w;
            }
            else
                UsageError("Unknown option '--"+name+"'");
            continue;
        }
        // Short options, combined as in bcm 1.65: -m2b100, -fx-.
        for (size_t i=1; i<a.size(); ++i)
        {
            const char c=a[i];
            switch (c)
            {
            case '0': case '1': case '2': case '3': case '4':
            case '5': case '6': case '7': case '8': case '9':
                break; // bcm 1.65 accepted level digits and ignored them
            case 'b':
            {
                const char* v=a.c_str()+i+1;
                char* end=NULL;
                errno=0;
                const long mb=strtol(v, &end, 10);
                if (end==v || errno || mb<1 || mb>BCM_MAX_BLOCK_MB)
                    UsageError(Fmt("Block size is out of range (1..%d MB)", BCM_MAX_BLOCK_MB));
                o.bsize=int(mb<<20);
                o.bsize_set=true;
                i=size_t(end-a.c_str())-1;
                break;
            }
            case 'j':
            {
                const char* v=a.c_str()+i+1;
                char* end=NULL;
                errno=0;
                const long t=strtol(v, &end, 10);
                if (end==v || errno || t<0 || t>256)
                    UsageError("Thread count is out of range (0..256)");
                g_threads=int(t);
                i=size_t(end-a.c_str())-1;
                break;
            }
            case 'm':
                if (i+1<a.size() && a[i+1]>='0' && a[i+1]<='2')
                {
                    o.method=a[i+1]-'0';
                    ++i;
                }
                else
                    UsageError("Unknown method: use -m0, -m1 or -m2");
                break;
            case 'x':
                if (i+1<a.size() && a[i+1]=='+') { g_x86_mode=1; ++i; }
                else if (i+1<a.size() && a[i+1]=='-') { g_x86_mode=-1; ++i; }
                else g_x86_mode=0;
                break;
            case 'd': o.flag_d=true; break;
            case 't': o.flag_t=true; break;
            case 'f': o.force=true; break;
            case 'c': o.to_stdout=true; break;
            case 'q': ++o.quiet; break;
            case 'n': o.dry_run=true; break;
            case 'h': o.help=true; break;
            case 'V': o.version=true; break;
            case 'o':
                // A new option: its value is the next argument (-o FILE), never
                // glued (-oFILE), as the c-ex contract asks.
                if (i+1<a.size())
                    UsageError("option -o takes its file name as the next argument: -o FILE");
                else if (ai+1<args.size())
                    o.output=args[++ai];
                else
                    UsageError("option -o needs a file name");
                i=a.size();
                break;
            default:
                UsageError(Fmt("Unknown option '-%c'", c));
            }
        }
    }
}

// The output name for one input.
static std::string OutputFor(const std::string& in, bool decompress)
{
    if (g_opt.to_stdout)
        return "-";
    if (!g_opt.output.empty())
        return g_opt.output;
    std::string name;
    if (!decompress)
        name=in+".bcm";
    else if (EndsWith(in, ".bcm") && in.size()>4)
        name=in.substr(0, in.size()-4);
    else
        Fail("does not end in .bcm: give the output name (bcm x %s OUT, or -o OUT)",
             in.c_str());
    if (!g_opt.outdir.empty())
        name=Join(g_opt.outdir, BaseOf(name));
    return name;
}

static void SetUpConsole()
{
    const bool no_color=getenv("NO_COLOR") && *getenv("NO_COLOR");
    const char* term=getenv("TERM");
    const bool dumb=term && strcmp(term, "dumb")==0;
    if (g_opt.color==2 || g_opt.json)
        g_color_out=g_color_err=false;
    else if (g_opt.color==1)
    {
        // always: escape codes, unless the console cannot show them (a
        // Windows 7 or XP console), which gets plain text and a note.
        g_color_out=g_color_err=true;
#if defined(_WIN32)
        if ((sys::IsConsole(stdout, NULL) && !sys::ConsoleColor(stdout)) ||
            (sys::IsConsole(stderr, NULL) && !sys::ConsoleColor(stderr)))
        {
            g_color_out=g_color_err=false;
            sys::Write(stderr, "bcm: this console cannot show colours; writing plain text\n");
        }
#endif
    }
    else if (!no_color && !dumb)
    {
        g_color_out=sys::ConsoleColor(stdout);
        g_color_err=sys::ConsoleColor(stderr);
    }
    g_utf8=sys::ConsoleUtf8(stderr) && !dumb;
    g_progress_on= g_opt.progress!=2 && !g_opt.quiet && !g_opt.json && !dumb &&
                   (g_opt.progress==1 || sys::IsTty(stderr));
}

static int Run(int argc, char** argv)
{
    sys::InstallCancel();
    const std::vector<std::string> args=sys::Args(argc, argv);
    const size_t args_count=args.size();
    ParseArgs(args);
    Options& o=g_opt;
    if (o.output=="-")
    {
        // -o - is --stdout: the reports then go to stderr, away from the data.
        o.output.clear();
        o.to_stdout=true;
    }

    if (o.version)
    {
        Version();
        return 0;
    }
    if (o.help)
    {
        if (o.cmd==CMD_NONE)
            Usage(stdout);
        else
            CommandUsage(o.cmd);
        return 0;
    }

    // The classic flags pick the command when there is no command word.
    if (o.cmd==CMD_NONE)
    {
        o.legacy=true;
        o.cmd= o.flag_t? CMD_T: o.flag_d? CMD_X: CMD_A;
    }
    else if ((o.flag_t && o.cmd!=CMD_T) || (o.flag_d && o.cmd!=CMD_X))
        UsageError("-d and -t cannot be combined with a command other than x or t");

    if (o.files.empty() && o.cmd!=CMD_SELFTEST)
    {
        if (o.clean_temps && o.legacy)
        {
            SetUpConsole();
            RemoveOldTemps(o.outdir.empty()? ".": o.outdir);
            RemoveOldTemps(sys::TempDir());
            return 0;
        }
        if (args_count<=1)
        {
            Usage(stderr);
            return 2;
        }
        UsageError("No input file");
    }
    if (o.cmd==CMD_SELFTEST && !o.files.empty())
        UsageError("selftest takes no files");

    // Pairs and lists.
    std::vector<std::string> inputs=o.files;
    std::vector<std::string> outputs;
    const bool writes= o.cmd==CMD_A || o.cmd==CMD_X;
    if (writes)
    {
        if (inputs.size()==2 && !o.multiple && o.outdir.empty() && o.output.empty() && !o.to_stdout)
        {
            // IN OUT, as in bcm 1.65; '-' as OUT is standard output.
            if (inputs[1]=="-")
                o.to_stdout=true;
            else
                o.output=inputs[1];
            inputs.pop_back();
        }
        else if (inputs.size()>2 && !o.multiple && o.outdir.empty())
            UsageError("Too many arguments: give --multiple (or --output-dir) for more than two files");
        if (inputs.size()>1 && !o.output.empty())
            UsageError("-o names one output; with several inputs use --output-dir");
        if (inputs.size()>1 && o.to_stdout && o.cmd==CMD_A)
            UsageError("--stdout takes one input when compressing");
        for (size_t i=0; i<inputs.size(); ++i)
            if (inputs[i]=="-" && !o.to_stdout && o.output.empty())
                UsageError("An output file is required when reading standard input");
    }

    if (o.to_stdout && writes)
        g_msg=stderr;
    SetUpConsole();

#if defined(_OPENMP)
    {
        const int procs=omp_get_num_procs();
        // -j0: one per processor, but at most BCM_AUTO_THREADS. The BWT stops
        // getting faster around 8 threads, and the threads past that only
        // spin at libsais' barriers: on 64 processors -j0 burned ten times
        // the CPU of -j8 and finished later.
        if (g_threads==0)
            g_threads=procs<BCM_AUTO_THREADS? procs: BCM_AUTO_THREADS;
        else if (g_threads<0)
            g_threads=procs<BCM_DEFAULT_THREADS? procs: BCM_DEFAULT_THREADS;
        if (g_threads>2)
            omp_set_max_active_levels(2); // libsais' own team inside the overlap
    }
#else
    g_threads=1; // built without OpenMP
#endif

    if (o.cmd==CMD_SELFTEST)
        return DoSelftest();

    if (o.clean_temps)
    {
        std::vector<std::string> dirs;
        if (!o.outdir.empty())
            dirs.push_back(o.outdir);
        else if (!o.output.empty())
            dirs.push_back(DirOf(o.output));
        else
            for (size_t i=0; i<inputs.size(); ++i)
                if (inputs[i]!="-")
                    dirs.push_back(DirOf(inputs[i]));
        dirs.push_back(sys::TempDir()); // staging, bench and selftest files
        for (size_t i=0; i<dirs.size(); ++i)
        {
            bool seen=false;
            for (size_t k=0; k<i; ++k)
                seen|= dirs[k]==dirs[i];
            if (!seen)
                RemoveOldTemps(dirs[i]);
        }
    }

    int status=0;
    for (size_t i=0; i<inputs.size(); ++i)
    {
        const std::string& f=inputs[i];
        const std::string shown= f=="-"? "(stdin)": f;
        try
        {
            switch (o.cmd)
            {
            case CMD_A: DoCompress(f, OutputFor(f, false)); break;
            case CMD_X: DoDecompress(f, OutputFor(f, true), false); break;
            case CMD_T: DoDecompress(f, "", true); break;
            case CMD_INFO: DoInfo(f); break;
            case CMD_BENCH: DoBench(f); break;
            default: break;
            }
        }
        catch (BcmError& e)
        {
            if (e.code==3)
            {
                Error(shown, e.msg);
                Error("", "This is a bug in bcm-ex: please report it with the output of"
                          " bcm -V (see the FAQ in the wiki)");
                status=3;
            }
            else
            {
                if (o.to_stdout && (errno==EPIPE) && ferror(stdout))
                    return 141; // the reader went away: as SIGPIPE does
                Error(shown, e.msg);
                if (status==0)
                    status=1;
            }
        }
        catch (std::bad_alloc&)
        {
            Error(shown, "Out of memory");
            if (status==0)
                status=1;
        }
    }
    ClearProgress();
    if (fflush(stdout) && errno==EPIPE)
        return 141;
    return status;
}

} // namespace cli

int main(int argc, char** argv)
{
    try
    {
        return cli::Run(argc, argv);
    }
    catch (BcmError& e)
    {
        cli::Error("", e.msg);
        return e.code==3? 3: 1;
    }
    catch (...)
    {
        cli::Error("", "This is a bug in bcm-ex: an unexpected error; please report it"
                       " with the output of bcm -V");
        return 3;
    }
}

#endif // BCM_CLI_H
