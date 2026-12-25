using System.Text;

namespace Petrol.SourceMount;

// Port of core::math::Hash64 (PetrolEngine) so template names hash to the same ids as the
// engine's render template table.
public static class EngineHash64
{
    public static ulong HashString(string input, ulong level = 0) =>
        Hash(Encoding.UTF8.GetBytes(input), level);

    public static ulong Hash(ReadOnlySpan<byte> data, ulong level = 0)
    {
        unchecked
        {
            var length = (ulong)data.Length;
            var len = length;
            var a = level;
            var b = level;
            var c = 0x9e3779b97f4a7c13ul;
            var offset = 0;

            while (len >= 24)
            {
                a += ReadU64(data, offset);
                b += ReadU64(data, offset + 8);
                c += ReadU64(data, offset + 16);
                Mix64(ref a, ref b, ref c);
                offset += 24;
                len -= 24;
            }

            c += length;

            switch (len)
            {
                case 23: c += (ulong)data[offset + 22] << 56; goto case 22;
                case 22: c += (ulong)data[offset + 21] << 48; goto case 21;
                case 21: c += (ulong)data[offset + 20] << 40; goto case 20;
                case 20: c += (ulong)data[offset + 19] << 32; goto case 19;
                case 19: c += (ulong)data[offset + 18] << 24; goto case 18;
                case 18: c += (ulong)data[offset + 17] << 16; goto case 17;
                case 17: c += (ulong)data[offset + 16] << 8; goto case 16;
                case 16: b += (ulong)data[offset + 15] << 56; goto case 15;
                case 15: b += (ulong)data[offset + 14] << 48; goto case 14;
                case 14: b += (ulong)data[offset + 13] << 40; goto case 13;
                case 13: b += (ulong)data[offset + 12] << 32; goto case 12;
                case 12: b += (ulong)data[offset + 11] << 24; goto case 11;
                case 11: b += (ulong)data[offset + 10] << 16; goto case 10;
                case 10: b += (ulong)data[offset + 9] << 8; goto case 9;
                case 9: b += data[offset + 8]; goto case 8;
                case 8: a += (ulong)data[offset + 7] << 56; goto case 7;
                case 7: a += (ulong)data[offset + 6] << 48; goto case 6;
                case 6: a += (ulong)data[offset + 5] << 40; goto case 5;
                case 5: a += (ulong)data[offset + 4] << 32; goto case 4;
                case 4: a += (ulong)data[offset + 3] << 24; goto case 3;
                case 3: a += (ulong)data[offset + 2] << 16; goto case 2;
                case 2: a += (ulong)data[offset + 1] << 8; goto case 1;
                case 1: a += data[offset]; break;
            }

            Mix64(ref a, ref b, ref c);
            return c;
        }
    }

    private static ulong ReadU64(ReadOnlySpan<byte> data, int offset) =>
        (ulong)data[offset] |
        ((ulong)data[offset + 1] << 8) |
        ((ulong)data[offset + 2] << 16) |
        ((ulong)data[offset + 3] << 24) |
        ((ulong)data[offset + 4] << 32) |
        ((ulong)data[offset + 5] << 40) |
        ((ulong)data[offset + 6] << 48) |
        ((ulong)data[offset + 7] << 56);

    private static void Mix64(ref ulong a, ref ulong b, ref ulong c)
    {
        unchecked
        {
            a -= b; a -= c; a ^= c >> 43;
            b -= c; b -= a; b ^= a << 9;
            c -= a; c -= b; c ^= b >> 8;
            a -= b; a -= c; a ^= c >> 38;
            b -= c; b -= a; b ^= a << 23;
            c -= a; c -= b; c ^= b >> 5;
            a -= b; a -= c; a ^= c >> 35;
            b -= c; b -= a; b ^= a << 49;
            c -= a; c -= b; c ^= b >> 11;
            a -= b; a -= c; a ^= c >> 12;
            b -= c; b -= a; b ^= a << 18;
            c -= a; c -= b; c ^= b >> 22;
        }
    }
}
