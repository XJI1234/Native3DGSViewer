import { WebEngine } from './engine/engine';

export type { Pose } from './engine/camera';
export { Camera } from './engine/camera';
export type { EngineOptions, LoadOperation, Snapshot } from './engine/engine';
export type { DecoderInfo, DecoderOptions } from './model-io/decoder-options';
export {
    createModelDevice,
    getOrCreateModelDevice,
    type ModelDevice,
    verifyModelLicense,
} from './model-io/protection';
export type { SortingOptions, SortReason } from './render-core/sorting-policy';
export type {
    EngineError,
    ErrorCode,
    Limits,
    ModelProtection,
    Progress,
    Result,
    Source,
    Vec3,
} from './splat-types/index';
export { WebEngine };
export const createEngine = (options: import('./engine/engine').EngineOptions) => WebEngine.create(options);
export {
    importPublisher,
    inspectPublisher,
    listPublishers,
    modelLicenseCandidates,
    type PublisherInfo,
    publisherForLicense,
    publisherIsStored,
    removePublisher,
} from './model-io/publishers';
