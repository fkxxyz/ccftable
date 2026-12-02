# ccftable

A compact file format for numeric tables, with a codec that reads it straight into your arrays.

**Status: design stage. Nothing is installable yet.**

The format stores each column as integers on a decimal grid, steps them from a neighbouring value, and entropy-codes
them in independent chunks, so a range read decodes only the chunks it touches and a decode splits across cores. It
targets prices, quantities and other short-decimal series; other numeric data is stored exactly but gains less.

Scope of the first release: numeric columns only, no nulls, one-shot encoding of a whole table.

License: Apache-2.0.
