# WiseCode baseline design record

## Step 1 status

This step implements only the deterministic scalar arithmetic and canonical byte mapping required for the WiseCode baseline. It intentionally does **not** implement template expansion, H-matrix construction, coefficient search, encoding, decoding, or repair.

## Field contract

WiseCode uses a polynomial-basis GF(2^16) with the irreducible primitive polynomial
`x^16 + x^12 + x^3 + x + 1`. Its complete representation is `0x1100B`, and the low reduction portion used after the `x^16` carry is `0x100B`.

An element is exactly `uint16_t`: zero is `0x0000`, one is `0x0001`, and the designated primitive generator `x` is `0x0002`. Addition and subtraction are XOR, negation is identity, multiplication is polynomial carry-and-reduce, exponentiation is deterministic binary exponentiation, and inversion is `a^65534` with zero explicitly rejected.

Search-time and runtime code must call this same `wise_code/gf16` module. A second field implementation or use of the existing GF(2^8) path is forbidden because either would permit arithmetic drift.

## Canonical serialization

Each field element is serialized as exactly two bytes in big-endian order: high byte first. A chunk is mapped by consuming consecutive two-byte groups. Odd byte lengths are rejected; there is no implicit padding.

Future configuration and coefficient artifacts must represent `lambda` either as four uppercase hexadecimal digits (for example, `00AF`) or as an explicitly typed `uint16` numeric value. This step creates no placeholder or synthetic coefficients.

## Step 2 status

Step 2 implements only the deterministic structural incidence of the Appendix A.3 SPCM for the fixed parameters `n=100`, `k=96`, `m=4`, `alpha=16`, `n_msr=8`, and `b=2`. The matrix is represented as `16 x 1600` block elements, where each future block element is a `4 x 1` coefficient vector. Its scalar-expanded dimensions are therefore `64 x 1600`.

The structure module unfolds template position `p=i mod 8`, with `s=floor(p/4)` and `x=p mod 4`, and records only structural entries `(chunk, subchunk column, sub-stripe row, parameter slot)`. The parameter slot is `c_s`, identifying the future A.3 coefficient `lambda_(i*m+c_s)`; no lambda value is selected or stored.

The extracted paper text for Lemma A.1 appears to have lost a `!=` during OCR. The implementation and tests use the mathematically consistent structural rule: a row with `r_s==x` contains the four columns obtained by replacing digit `s` with `t in {0,1,2,3}`; otherwise it contains only column `r`.

## Planned modules (not implemented)

- `structure` / structural SPCM incidence — **implemented in step 2; no numeric H matrix**.
- `coefficient_search`: deterministic coefficient candidate generation and validation — **not implemented**.
- `reference_codec`: baseline encoder/decoder using the shared GF16 module — **not implemented**.
- `single_repair`: single-erasure repair planning and execution — **not implemented**.
- coefficient artifact: versioned coefficient storage, validation, and loading — **not implemented**.

The implemented modules are `gf16` (step 1) and structural SPCM incidence (step 2), with their tests and CMake targets. Numeric lambda vector construction/fill, coefficient search, codec, and repair remain not implemented.
