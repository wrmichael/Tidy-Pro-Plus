Host test for the Shelf SMB2 client (source/ShelfDual/ShelfV4/smb2.cpp).
Build: g++ -O2 -std=c++17 -I../../source/ShelfDual/ShelfV4 -o smbtest test_main.cpp ../../source/ShelfDual/ShelfV4/smb2.cpp
Run:   ./smbtest <host> <share> <domain> <user> <pass> [path]
Verified 2026-12-19 against impacket (SMB 2.0.2) and Samba 4.19
(SMB 2.1, server signing = mandatory): auth, list root/subdir, read 200 KB,
wrong password rejected. Crypto vectors (MD4/MD5/SHA-256/HMAC/RC4/NT hash) included.
