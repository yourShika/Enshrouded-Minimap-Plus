param(
    [Parameter(Mandatory = $true)][string]$DxCompiler,   # path to a dxcompiler.dll built with SPIR-V codegen
    [Parameter(Mandatory = $true)][string]$Source,
    [Parameter(Mandatory = $true)][string]$Entry,
    [Parameter(Mandatory = $true)][string]$Profile,      # vs_6_0 / ps_6_0
    [Parameter(Mandatory = $true)][string]$Output,
    [string[]]$Extra = @()
)
# Calls IDxcCompiler3::Compile directly (dxc.exe 1.6 from the Windows SDK rejects -spirv
# during option parsing, but a newer dxcompiler.dll with SpirvEmitter accepts it).
$code = @"
using System;
using System.Runtime.InteropServices;
public static class DxcSpirv
{
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr LoadLibraryW(string p);
    [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr m, string n);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)] delegate int CreateInstanceFn(ref Guid clsid, ref Guid iid, out IntPtr obj);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)] delegate int CompileFn(IntPtr self, ref DxcBuffer src, IntPtr[] args, uint argc, IntPtr include, ref Guid riid, out IntPtr result);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)] delegate int GetStatusFn(IntPtr self, out int hr);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)] delegate int GetBlobFn(IntPtr self, out IntPtr blob);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)] delegate IntPtr PtrFn(IntPtr self);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)] delegate UIntPtr SizeFn(IntPtr self);
    [StructLayout(LayoutKind.Sequential)] public struct DxcBuffer { public IntPtr Ptr; public UIntPtr Size; public uint Encoding; }
    static T V<T>(IntPtr obj, int slot) { IntPtr vt = Marshal.ReadIntPtr(obj); return (T)(object)Marshal.GetDelegateForFunctionPointer(Marshal.ReadIntPtr(vt, slot * IntPtr.Size), typeof(T)); }
    static byte[] BlobBytes(IntPtr blob) {
        if (blob == IntPtr.Zero) return new byte[0];
        IntPtr p = V<PtrFn>(blob, 3)(blob); ulong n = (ulong)V<SizeFn>(blob, 4)(blob);
        byte[] b = new byte[n]; if (n > 0) Marshal.Copy(p, b, 0, (int)n); return b; }
    public static string Compile(string dll, string source, string[] args, out byte[] spirv)
    {
        spirv = null;
        IntPtr mod = LoadLibraryW(dll); if (mod == IntPtr.Zero) return "LoadLibrary failed " + Marshal.GetLastWin32Error();
        var create = (CreateInstanceFn)Marshal.GetDelegateForFunctionPointer(GetProcAddress(mod, "DxcCreateInstance"), typeof(CreateInstanceFn));
        Guid clsid = new Guid("73e22d93-e6ce-47f3-b5bf-f0664f39c1b0"); // CLSID_DxcCompiler
        Guid iid3 = new Guid("228B4687-5A6A-4730-900C-9702B2203F54");  // IID_IDxcCompiler3
        IntPtr compiler; int hr = create(ref clsid, ref iid3, out compiler);
        if (hr != 0) return "DxcCreateInstance hr=0x" + hr.ToString("X8");
        byte[] src = System.Text.Encoding.UTF8.GetBytes(source);
        GCHandle h = GCHandle.Alloc(src, GCHandleType.Pinned);
        IntPtr[] argv = new IntPtr[args.Length];
        for (int i = 0; i < args.Length; ++i) argv[i] = Marshal.StringToHGlobalUni(args[i]);
        try {
            DxcBuffer buf = new DxcBuffer { Ptr = h.AddrOfPinnedObject(), Size = (UIntPtr)src.Length, Encoding = 65001 };
            Guid iidResult = new Guid("58346CDA-DDE7-4497-9461-6F87AF5E0659"); // IID_IDxcResult
            IntPtr result; hr = V<CompileFn>(compiler, 3)(compiler, ref buf, argv, (uint)argv.Length, IntPtr.Zero, ref iidResult, out result);
            if (hr != 0) return "Compile hr=0x" + hr.ToString("X8");
            int status; V<GetStatusFn>(result, 3)(result, out status);
            IntPtr err; V<GetBlobFn>(result, 5)(result, out err);
            string errText = System.Text.Encoding.UTF8.GetString(BlobBytes(err)).TrimEnd('\0');
            if (status != 0) return "status=0x" + status.ToString("X8") + "\n" + errText;
            IntPtr obj; V<GetBlobFn>(result, 4)(result, out obj);
            spirv = BlobBytes(obj);
            return "ok" + (errText.Length > 0 ? "\n" + errText : "");
        } finally { h.Free(); foreach (var a in argv) Marshal.FreeHGlobal(a); }
    }
}
"@
Add-Type -TypeDefinition $code -Language CSharp
$text = [System.IO.File]::ReadAllText($Source)
$arguments = @('-spirv', '-T', $Profile, '-E', $Entry, '-fspv-target-env=vulkan1.0', '-O3') + $Extra
$bytes = $null
$msg = [DxcSpirv]::Compile($DxCompiler, $text, [string[]]$arguments, [ref]$bytes)
Write-Output $msg
if ($bytes -ne $null -and $bytes.Length -gt 0) {
    [System.IO.File]::WriteAllBytes($Output, $bytes)
    Write-Output ("wrote {0} bytes -> {1}" -f $bytes.Length, $Output)
}
