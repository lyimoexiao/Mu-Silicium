# Driver packages

The binary driver packages are intentionally not committed to this repository.
They are taken from the official Microsoft Surface Pro 9 5G driver package:

https://www.microsoft.com/en-us/download/details.aspx?id=105941

Extract the MSI with an administrative install:

```powershell
msiexec /a SurfacePro9-5G_Win11_22631_26.062.19189.0.msi /qn `
  TARGETDIR=C:\muyu-surface-drivers
```

Then copy the following directories from
`C:\muyu-surface-drivers\SurfaceUpdate` into this directory:

`qcgpio8280`, `qci2c8280`, `qcspi8280`, `qcuart8280`, `qcpmicgpio8280`,
`qcglink8280`, `qcpmicglink8280`, `qcipcc8280`.

`tools/pe_patch.py` copies this tree to `X:\Drivers` in the PE image. If the
directory is empty, the PE is still patched, but no drivers are injected.
