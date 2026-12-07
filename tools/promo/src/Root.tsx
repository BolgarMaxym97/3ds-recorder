import React from 'react';
import {Composition} from 'remotion';
import {ModelTest} from './ModelTest';
import {Cover} from './Cover';
import {Promo} from './Promo';
import {V2} from './shots-2x';
import {V1} from './timeline';

export const Root: React.FC = () => (
	<>
		<Composition id="Promo" component={Promo} durationInFrames={V1.total} fps={30} width={1920} height={1080} defaultProps={{tl: V1}} />
		<Composition id="Promo2" component={Promo} durationInFrames={V2.total * 2} fps={60} width={1920} height={1080} defaultProps={{tl: V2}} />
		<Composition id="ModelTest" component={ModelTest} durationInFrames={1} fps={30} width={1280} height={720} defaultProps={{view: 0, lid: 110}} />
		<Composition id="Cover" component={Cover} durationInFrames={300} fps={30} width={1280} height={640} />
	</>
);
