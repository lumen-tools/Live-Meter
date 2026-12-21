## What's new in 1.1.7

- **UIAccess really works now (Windows setup):** the signing certificate of 1.1.6 was made as a certificate authority, which Windows does not accept as the signer of a program, so it refused UIAccess and Live Meter ran without it (covered by Lossless Scaling's picture). The certificate is now an ordinary code signing certificate: installed with **Live Meter Setup.exe**, the overlay stays above Lossless Scaling.
