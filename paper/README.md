# Paper source

IEEE-format draft (IEEEtran). Build from the repository root with MiKTeX:

    .\paper\build.ps1 paper\main.tex -Bib

`main.pdf` is the last build. `tracker.tex` holds the section status tables shown at the end of the PDF.
Set `\showphfalse` near the top of `main.tex` to hide the placeholders.
`instrumentation_spec.md` lists what the firmware logs so the paper's metrics can be computed.
