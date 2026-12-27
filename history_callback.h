#pragma once

// All views are borrowed on the render thread for this callback only.
typedef void (*HistoryPack)(ID3D11ShaderResourceView *beforeFG, unsigned generated,
                            unsigned passes, ID3D11ShaderResourceView *decisions,
                            ID3D11ShaderResourceView *plate, unsigned requested,
                            ID3D11ShaderResourceView *raster,ID3D11ShaderResourceView *interior);
