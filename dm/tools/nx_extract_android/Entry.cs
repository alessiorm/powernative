// The exported entries of libnx_extract.so (build.sh lib, NativeLib=Shared). Both run nx_extract's Main (../nx_extract/Program.cs) in the caller's process and thread,
// with nx_extract's arguments (argv[0] = prod.keys, as the executable's) and what it prints (standard output and standard error, its [RED] lines) appended to the file
// log (NULL: nowhere). They return Main's exit code (0 done, 2 usage, 3 damaged package, 4 sparse base without its update, 5 unreadable package in --contents,
// 6 keys missing); an exception that escapes Main returns 70 with a [RED] line. Calls are serialized (Program.cs keeps its damaged-file list in statics).
//   int nx_extract_main(int argc, const char **argv, const char *log)                    C (ctypes, a test runner)
//   jint Java_dev_nxnative_android_NspExtract_run0(JNIEnv*, jclass, jstring args, jstring log)   the launcher (NspExtract.run0): args = the arguments joined by '\n'
// The three uses: <keys> --contents <nsp|xci>... (title IDs and versions), <keys> <base> <update|-> <out dir> --dump --app <id> (base + update into a dump folder),
// <keys> --aoc <dlc> <out dir> <DLC id> (a DLC's RomFS). Key values are never printed (Program.cs names missing keys only).
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

static unsafe class NxExtractEntry
{
    static readonly object Once = new();

    [UnmanagedCallersOnly(EntryPoint = "nx_extract_main")]
    static int C(int argc, byte** argv, byte* log)
    {
        var args = new string[argc];
        for (int i = 0; i < argc; i++) args[i] = Marshal.PtrToStringUTF8((IntPtr)argv[i]);
        return Run(args, log != null ? Marshal.PtrToStringUTF8((IntPtr)log) : null);
    }

    // JNI function table slots (the JNI specification's numbering): GetStringLength 164, GetStringChars 165, ReleaseStringChars 166. UTF-16, not modified UTF-8: file names
    // with characters outside the BMP arrive as they are
    [UnmanagedCallersOnly(EntryPoint = "Java_dev_nxnative_android_NspExtract_run0")]
    static int Jni(IntPtr env, IntPtr cls, IntPtr jargs, IntPtr jlog)
    {
        string args = JString(env, jargs), log = JString(env, jlog);
        return Run(args == null ? Array.Empty<string>() : args.Split('\n'), log);
    }

    static string JString(IntPtr env, IntPtr s)
    {
        if (s == IntPtr.Zero) return null;
        IntPtr* fn = *(IntPtr**)env;
        int n = ((delegate* unmanaged<IntPtr, IntPtr, int>)fn[164])(env, s);
        char* c = ((delegate* unmanaged<IntPtr, IntPtr, byte*, char*>)fn[165])(env, s, null);
        try { return new string(c, 0, n); }
        finally { ((delegate* unmanaged<IntPtr, IntPtr, char*, void>)fn[166])(env, s, c); }
    }

    static int Run(string[] args, string log)
    {
        lock (Once)
        {
            var w = log != null ? new StreamWriter(log, true, new UTF8Encoding(false)) { AutoFlush = true } : StreamWriter.Null;
            TextWriter o = Console.Out, e = Console.Error;
            Console.SetOut(w); Console.SetError(w);
            try { return P.Main(args); }
            catch (Exception x) { w.WriteLine("[RED] nx_extract: " + x.GetType().Name + ": " + x.Message); return 70; }
            finally { Console.SetOut(o); Console.SetError(e); w.Dispose(); }
        }
    }
}
